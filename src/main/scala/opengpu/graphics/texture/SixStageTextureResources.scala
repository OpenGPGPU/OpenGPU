package opengpu.graphics

import chisel3._
import chisel3.util._

/** Checked internal resource records for the six shader stages. ES 3.2 section 11.1.3.5 counts each active (stage,
  * texture unit) pair.
  */
object SixStageTextureResources {
  val version = 2
  val rootMagic = BigInt("47585202", 16); val bindingMagic = BigInt("47584202", 16)
  val stages = 6
  val privateSlots = 32
  val combinedUnits = 96
  val arraySelectFunction = 62
  def legal(r: ShaderTextureResources): Bool = (r.version === 0.U && r.address === 0.U) ||
    (r.version === version.U && r.address(5, 0) === 0.U && r.address.pad(33) + 128.U <= (BigInt(1) << 32).U)
}

/** An injective API-unit -> private-slot map. Slots may be sparse, including31. Four seven-bit API IDs per word leave
  * the high four bits canonical zero. Inactive slots encode zero; API unit0 remains legal when its active bit is1.
  */
class SixStageTextureMap extends Bundle {
  val activeMask = UInt(SixStageTextureResources.privateSlots.W)
  val words = Vec(SixStageTextureResources.privateSlots / 4, UInt(28.W))
}
object SixStageTextureMap {
  import SixStageTextureResources.{combinedUnits, privateSlots}
  private val indices = 0 until privateSlots
  def unit(m: SixStageTextureMap, i: Int): UInt = m.words(i / 4)(7 * (i % 4) + 6, 7 * (i % 4))
  def legal(m: SixStageTextureMap): Bool = {
    val slots = indices.map(i => Mux(m.activeMask(i), unit(m, i) < combinedUnits.U, unit(m, i) === 0.U))
    val unique =
      for (i <- indices; j <- 0 until i) yield !(m.activeMask(i) && m.activeMask(j) && unit(m, i) === unit(m, j))
    (slots ++ unique).reduce(_ && _)
  }
  def contains(m: SixStageTextureMap, api: UInt): Bool = api < combinedUnits.U &&
    indices.map(i => m.activeMask(i) && unit(m, i) === api).reduce(_ || _)
  def slot(m: SixStageTextureMap, api: UInt): UInt =
    Mux1H(indices.map(i => m.activeMask(i) && unit(m, i) === api), indices.map(_.U(32.W)))
}
class SixStageTextureStageResources extends Bundle {
  val resources = new ShaderTextureResources
  val bindingMap = new SixStageTextureMap
}
object SixStageTextureStageResources {
  def legal(stage: SixStageTextureStageResources): Bool =
    SixStageTextureResources.legal(stage.resources) && SixStageTextureMap.legal(stage.bindingMap) &&
      Mux(
        stage.bindingMap.activeMask.orR,
        stage.resources.version === SixStageTextureResources.version.U,
        stage.asUInt === 0.U
      )
}

/** Trusted immutable task metadata: API bindings are captured once at actual task acceptance. Numeric fields alone
  * never grant an executable capability; the future protected BUILD must retain the actual resource refs/VM lease.
  */
class SixStageTextureTaskResources extends Bundle {
  val identity = new GraphicsWorkIdentity
  val stage = Vec(SixStageTextureResources.stages, new SixStageTextureStageResources)
}
object SixStageTextureTaskResources {
  def legal(s: SixStageTextureTaskResources): Bool = {
    val count = s.stage.map(v => PopCount(v.bindingMap.activeMask).pad(9)).reduce(_ +& _)
    s.stage.map(SixStageTextureStageResources.legal).reduce(_ && _) && count <= SixStageTextureResources.combinedUnits.U
  }
}

/** Actual-task identity is independent of an optional uniform block. The protected producer must source it from
  * captured GNT/GVS/GNG metadata.
  */
class SixStageTextureTaskBinding extends Bundle {
  val workIdentity = new GraphicsWorkIdentity
  val namespace = new SixStageTextureTaskResources
}
object SixStageTextureTaskBinding {
  def legal(b: SixStageTextureTaskBinding): Bool = SixStageTextureTaskResources.legal(b.namespace) &&
    b.workIdentity.asUInt === b.namespace.identity.asUInt
}
