package opengpu.graphics

import chisel3._
import chisel3.util._

/** Version0 is canonical disabled state. Version1 points to an immutable GXR1 root (128 bytes); address zero is legal
  * when version1 is selected.
  */
class ShaderTextureResources extends Bundle { val version = UInt(2.W); val address = UInt(32.W) }
object ShaderTextureResources {

  /** Binding namespace shared by vertex/fragment fetch, sampling and size queries. */
  val maxBindings = 32
  def legal(r: ShaderTextureResources): Bool = (r.version === 0.U && r.address === 0.U) ||
    (r.version === 1.U && r.address(5, 0) === 0.U && r.address.pad(33) + 128.U <= (BigInt(1) << 32).U)
  def fields(base: Int, prefix: String, r: ShaderTextureResources): Seq[NativeTypedGraphicsLayout.Field] =
    Seq(
      NativeTypedGraphicsLayout.Field(prefix + "version", base, r.version),
      NativeTypedGraphicsLayout.Field(prefix + "address", base + 1, r.address)
    )
}
class ShaderTextureRootRecord(stageWidth: Int = 1, val sixStageTexture: Boolean = false) extends Bundle {
  def this(stageWidth: Int) = this(stageWidth, false)
  require(if (sixStageTexture) stageWidth == 3 else stageWidth == 1 || stageWidth == 2)
  val bindingMap = if (sixStageTexture) Some(new SixStageTextureMap) else None
  val identity = new GraphicsWorkIdentity; val stage = UInt(stageWidth.W); val bindingCount = UInt(32.W)
  val bindingsBase = UInt(32.W); val bindingsLimit = UInt(33.W)
  val imagesBase = UInt(32.W); val imagesLimit = UInt(33.W)
  val samplersBase = UInt(32.W); val samplersLimit = UInt(33.W)
}
object ShaderTextureRootLayout {
  val magic = BigInt("47585201", 16); val words = 32
  def fields(d: ShaderTextureRootRecord): Seq[NativeTypedGraphicsLayout.Field] = {
    import NativeTypedGraphicsLayout.Field
    Seq(
      Field("identity.context", 3, d.identity.context),
      Field("identity.pass", 4, d.identity.pass),
      Field("identity.generation", 5, d.identity.generation),
      Field("stage", 6, d.stage),
      Field("bindingCount", 7, d.bindingCount),
      Field("bindingsBase", 8, d.bindingsBase),
      Field("bindingsLimit", 9, d.bindingsLimit),
      Field("imagesBase", 11, d.imagesBase),
      Field("imagesLimit", 12, d.imagesLimit),
      Field("samplersBase", 14, d.samplersBase),
      Field("samplersLimit", 16, d.samplersLimit)
    ) ++
      d.bindingMap.toSeq.flatMap(m =>
        Seq(Field("activeMask", 18, m.activeMask)) ++ (0 until 8).map(i => Field("apiMap." + i, 19 + i, m.words(i)))
      )
  }
}
class ShaderTextureBindingRecord(stageWidth: Int = 1, sixStageTexture: Boolean = false) extends Bundle {
  def this(stageWidth: Int) = this(stageWidth, false)
  require(if (sixStageTexture) stageWidth == 3 else stageWidth == 1 || stageWidth == 2)
  val identity = new GraphicsWorkIdentity; val stage = UInt(stageWidth.W); val unit = UInt(32.W)
  val imageHandle = UInt(32.W); val samplerHandle = UInt(32.W); val expectedType = UInt(2.W); val target = UInt(3.W)
}
object ShaderTextureBindingLayout {
  val magic = BigInt("47584201", 16); val words = 16
  def fields(d: ShaderTextureBindingRecord): Seq[NativeTypedGraphicsLayout.Field] = {
    import NativeTypedGraphicsLayout.Field
    Seq(
      Field("identity.context", 3, d.identity.context),
      Field("identity.pass", 4, d.identity.pass),
      Field("identity.generation", 5, d.identity.generation),
      Field("stage", 6, d.stage),
      Field("unit", 7, d.unit),
      Field("imageHandle", 8, d.imageHandle),
      Field("samplerHandle", 9, d.samplerHandle),
      Field("expectedType", 10, d.expectedType),
      Field("target", 11, d.target)
    )
  }
}

/** Graphics checks the map against the retained attachment. Compute can use the map in the immutable task root. A
  * compute host with checked bindings also supports legacy roots for existing publications.
  */
private[graphics] final class ShaderTextureNamespace(
    resources: ShaderTextureResources,
    root: ShaderTextureRootRecord,
    capturedMap: Option[SixStageTextureMap],
    checkedComputeRoot: Boolean
) {
  require(!checkedComputeRoot || root.sixStageTexture)
  private val checked = resources.version === SixStageTextureResources.version.U
  private val expected = root.bindingMap.map(map => if (checkedComputeRoot) map else capturedMap.get)
  def legal: Bool =
    if (root.sixStageTexture && checkedComputeRoot)
      (checked && SixStageTextureResources.legal(resources)) ||
      (resources.version === 1.U && ShaderTextureResources.legal(resources))
    else if (root.sixStageTexture) checked && SixStageTextureResources.legal(resources)
    else resources.version === 1.U && ShaderTextureResources.legal(resources)

  def slot(unit: UInt): UInt = expected
    .map { map =>
      val mapped = SixStageTextureMap.slot(map, unit)
      if (checkedComputeRoot) Mux(checked, mapped, unit) else mapped
    }
    .getOrElse(unit)

  def matches(unit: UInt): Bool = expected
    .map { map =>
      val rootMap = root.bindingMap.get
      val checkedMap = SixStageTextureMap.legal(map) && rootMap.asUInt === map.asUInt &&
        SixStageTextureMap.contains(map, unit) && (rootMap.activeMask >> root.bindingCount) === 0.U
      if (checkedComputeRoot) Mux(checked, checkedMap, rootMap.asUInt === 0.U) else checkedMap
    }
    .getOrElse(true.B)

  // Only kernel-built roots may opt in. Both header words must carry the marker.
  // Strip it on line zero only, then check the complete original record and namespace.
  def boundedRoot(data: UInt): Bool = data(7) && data(64 + 7)
  def receiveRoot(
      fields: Seq[NativeTypedGraphicsLayout.Field],
      line: UInt,
      data: UInt,
      write: Bool,
      allowBounds: Boolean = true
  ): Bool = {
    val bounded = allowBounds.B && line === 0.U && boundedRoot(data)
    val headerMask = ((BigInt(1) << 7) | (BigInt(1) << 71)).U
    receive(
      fields,
      ShaderTextureRootLayout.words,
      ShaderTextureRootLayout.magic,
      SixStageTextureResources.rootMagic,
      line,
      Mux(bounded, data ^ headerMask, data),
      write
    )
  }

  def receive(
      fields: Seq[NativeTypedGraphicsLayout.Field],
      words: Int,
      legacyMagic: BigInt,
      checkedMagic: BigInt,
      line: UInt,
      data: UInt,
      write: Bool
  ): Bool = {
    val malformed = NativeTypedGraphicsLayout.receive(
      fields,
      words,
      if (root.sixStageTexture) checkedMagic else legacyMagic,
      line,
      data,
      write,
      alternateRecord = Option.when(checkedComputeRoot)(legacyMagic -> 1)
    )
    if (checkedComputeRoot) malformed || (line === 0.U && (data(31, 0) === checkedMagic.U) =/= checked)
    else malformed
  }
}

/** One immutable instruction coordinate packet. All coordinates and level stay full width until admission; component
  * and binding unit are instruction operands.
  */
class ShaderTextureCoordinateRecord extends Bundle {
  val identity = new GraphicsWorkIdentity
  val x = UInt(32.W); val y = UInt(32.W); val z = UInt(32.W); val layer = UInt(32.W); val face = UInt(32.W);
  val level = UInt(32.W)
}
object ShaderTextureCoordinateLayout {
  val magic = BigInt("47585101", 16); val words = 16
  def fields(d: ShaderTextureCoordinateRecord): Seq[NativeTypedGraphicsLayout.Field] = {
    import NativeTypedGraphicsLayout.Field
    Seq(
      Field("identity.context", 3, d.identity.context),
      Field("identity.pass", 4, d.identity.pass),
      Field("identity.generation", 5, d.identity.generation),
      Field("x", 6, d.x),
      Field("y", 7, d.y),
      Field("z", 8, d.z),
      Field("layer", 9, d.layer),
      Field("face", 10, d.face),
      Field("level", 11, d.level)
    )
  }
}
object ShaderTextureFetchOpcode {
  // tex.fetch.c rd,packet,unit: custom0,funct7=2,funct3=c (0..3).
  // vtex.fetch.c vd,packets,units: custom1,funct6=2,funct3=c; RVV vm retained.
  def scalar(i: UInt): Bool = i(6, 0) === "h0b".U && i(31, 25) === 2.U && i(14, 12) < 4.U
  def vector(i: UInt): Bool = i(6, 0) === "h2b".U && i(31, 26) === 2.U && i(14, 12) < 4.U
}
