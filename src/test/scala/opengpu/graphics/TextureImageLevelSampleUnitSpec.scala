package opengpu.graphics

import chisel3._
import chisel3.util._
import opengpu.config.GpuConfig
import opengpu.core.memory.{ComputeMemoryRequest, ComputeMemoryResponse, TranslatedLineClient, VectorTlbFlush}
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec
import scala.collection.mutable

private[graphics] object TextureSamplingReference {
  import TextureFilterReference.{bits, value}
  case class Axis(first: Int, second: Int, weight: BigInt)
  def axis(raw: BigInt, n: Int, mode: Int, linear: Boolean, offset: Int = 0): Axis = {
    val e = ((raw >> 23) & 255).toInt; require(e != 255 && n > 0)
    val m = (raw & 0x7fffff) + (if (e == 0) BigInt(0) else BigInt(1) << 23); val shift = if (e == 0) -149 else e - 150
    val den = if (shift < 0) BigInt(1) << (-shift) else BigInt(1)
    val num = (if (raw.testBit(31)) -m else m) * (if (shift > 0) BigInt(1) << shift else BigInt(1))
    val bounded =
      if (mode == 1 && offset == 0) num.max(0).min(den)
      else if (mode == 1) num.max(-den * 16).min(den * 16)
      else if (mode == 3) num.max(-den).min(den * 2)
      else num
    val numerator = bounded * n * 2 + BigInt(offset) * den * 2 - (if (linear) den else BigInt(0));
    val denominator = den * 2
    val div = numerator / denominator; val floor = if (numerator % denominator < 0) div - 1 else div
    def mod(i: BigInt, d: BigInt): BigInt = ((i % d) + d) % d
    def wrapped(i: BigInt): Int = mode match {
      case 0 => mod(i, n).toInt
      case 1 => i.max(0).min(n - 1).toInt
      case 2 => val j = mod(i, 2 * n); (if (j < n) j else 2 * n - 1 - j).toInt
      case 3 => i.max(-1).min(n).toInt
    }
    val fraction = if (linear) numerator - floor * denominator else BigInt(0)
    val decimal = new java.math.BigDecimal(fraction.bigInteger).divide(new java.math.BigDecimal(denominator.bigInteger))
    Axis(
      wrapped(floor),
      wrapped(if (linear) floor + 1 else floor),
      bits(java.lang.Float.parseFloat(decimal.toPlainString))
    )
  }
  // Independent direction-vector projection, with full integer division.
  def cube(face: Int, i: Int, j: Int, n: Int): (Int, Int, Int) = {
    val bx = i < 0 || i >= n; val by = j < 0 || j >= n
    if (!bx && !by) return (face, i, j)
    if (bx && by) return (face, i.max(0).min(n - 1), j.max(0).min(n - 1))
    val sc = 2 * i + 1 - n; val tc = 2 * j + 1 - n
    val (x, y, z) = face match {
      case 0 => (n, -tc, -sc); case 1 => (-n, -tc, sc); case 2 => (sc, n, tc)
      case 3 => (sc, -n, -tc); case 4 => (sc, -tc, n); case 5  => (-sc, -tc, -n)
    }
    val major = Seq(x.abs, y.abs, z.abs).max
    val (f, s, t) = if (x.abs == major) { if (x > 0) (0, -z, -y) else (1, z, -y) }
    else if (y.abs == major) { if (y > 0) (2, x, z) else (3, x, -z) }
    else { if (z > 0) (4, x, -y) else (5, -x, -y) }
    (f, ((s.toLong + major) * n / (2L * major)).toInt, ((t.toLong + major) * n / (2L * major)).toInt)
  }
  def comparison(ref: BigInt, depth: BigInt, function: Int, fixed: Boolean): BigInt = {
    def clamp(v: Float): Float = math.max(0.0f, math.min(1.0f, v))
    val a = if (fixed) clamp(value(ref)) else value(ref); val b = if (fixed) clamp(value(depth)) else value(depth)
    val pass = function match {
      case 0 => false; case 1  => a < b; case 2 => a == b; case 3 => a <= b; case 4 => a > b; case 5 => a != b;
      case 6 => a >= b; case 7 => true
    }
    if (pass) bits(1.0f) else BigInt(0)
  }
}
private class CubeTapHarness extends Module {
  val io = IO(new Bundle {
    val face = Input(UInt(3.W)); val x = Input(SInt(16.W)); val y = Input(SInt(16.W)); val n = Input(UInt(14.W));
    val out = Output(new TextureCubeTap)
  })
  io.out := TextureCubeTap(io.face, io.x, io.y, io.n)
}
private class LevelSampleHarness(translated: Boolean = false) extends Module {
  private val config = GpuConfig(lanes = 4, warps = 2)
  val io = IO(new Bundle {
    val in = Flipped(Decoupled(new TextureImageLevelSampleRequest));
    val out = Decoupled(new TextureImageLevelSampleResult)
    val memoryRequest = Decoupled(new ComputeMemoryRequest(config, 64, 8));
    val memoryResponse = Flipped(Decoupled(new ComputeMemoryResponse(64, 8)))
    val cancel = Input(Bool()); val invalidate = Input(Bool()); val busy = Output(Bool()); val satp = Input(UInt(32.W));
    val flush = Flipped(Valid(new VectorTlbFlush(config)))
  })
  private val sample = Module(new TextureImageLevelSampleUnit(config)); sample.io.in <> io.in; io.out <> sample.io.out
  sample.io.cancel := io.cancel; sample.io.invalidate := io.invalidate; io.busy := sample.io.busy
  if (translated) {
    val vm = Module(new TranslatedLineClient(config, 4, preserveCachePolicy = true))
    vm.io.in <> sample.io.memoryRequest; sample.io.memoryResponse <> vm.io.out; vm.io.satp := io.satp;
    vm.io.flush <> io.flush
    val arb = Module(new RRArbiter(new ComputeMemoryRequest(config, 64, 8), 2))
    arb.io.in(0).valid := vm.io.memReq.valid; arb.io.in(0).bits := vm.io.memReq.bits;
    arb.io.in(0).bits.transactionId := vm.io.memReq.bits.transactionId.pad(3)
    vm.io.memReq.ready := arb.io.in(0).ready; arb.io.in(1).valid := vm.io.pageWalk.valid;
    arb.io.in(1).bits := vm.io.pageWalk.bits
    arb.io.in(1).bits.transactionId := 4.U; vm.io.pageWalk.ready := arb.io.in(1).ready; io.memoryRequest <> arb.io.out
    val walk = io.memoryResponse.bits.transactionId === 4.U
    vm.io.memResp.valid := io.memoryResponse.valid && !walk; vm.io.memResp.bits := io.memoryResponse.bits
    vm.io.pageWalkResp.valid := io.memoryResponse.valid && walk; vm.io.pageWalkResp.bits := io.memoryResponse.bits;
    vm.io.pageWalkResp.bits.transactionId := 0.U
    io.memoryResponse.ready := Mux(walk, vm.io.pageWalkResp.ready, vm.io.memResp.ready)
  } else {
    io.memoryRequest.valid := sample.io.memoryRequest.valid; io.memoryRequest.bits := sample.io.memoryRequest.bits
    sample.io.memoryRequest.ready := io.memoryRequest.ready; sample.io.memoryResponse.valid := io.memoryResponse.valid
    sample.io.memoryResponse.bits := io.memoryResponse.bits; io.memoryResponse.ready := sample.io.memoryResponse.ready
  }
}
class TextureImageLevelSampleUnitSpec extends AnyFlatSpec {
  import WindowRecordTest._
  import TextureFilterReference.{bits, filter}
  import TextureSamplingReference._
  private case class Image(
      format: Int,
      target: Int = 0,
      w: Int = 7,
      h: Int = 5,
      d: Int = 3,
      layers: Int = 3,
      base: BigInt = 0x10003c,
      nanDepth: Boolean = false,
      finiteFloatColors: Boolean = false
  ) {
    val stencil = format == 64; val compressed = format >= 54 && format < 64
    val info =
      if (compressed || stencil) None else Some(ImageFormatReference.format(ImageFormatReference.names(format)))
    val bytes = if (stencil) 1 else if (compressed) CompressedImageReference.format(format).bytes else info.get.bytes
    val width = w; val height = if (target == 2 || target == 4) w else h; val depth = if (target == 3) d else 1;
    val count = if (target == 1 || target == 4) layers else 1
    val columns = if (compressed) (width + 3) / 4 else width; val rows = if (compressed) (height + 3) / 4 else height
    val row = columns * bytes + 13; val plane = (rows - 1) * row + columns * bytes
    val slice = if (target == 3) plane + 7 else 0;
    val layerPitch = if (target == 1 || target == 2 || target == 4) plane + 11 else 0
    val planes = if (target == 2) 6 else if (target == 4) 6 * layers else count
    val limit = base + (planes - 1) * layerPitch + (depth - 1) * slice + plane
    val kind = if (stencil) 1 else if (compressed) 0 else info.get.kind
    def address(x: Int, y: Int, z: Int = 0, layer: Int = 0, face: Int = 0): BigInt =
      base + (if (compressed) x / 4 else x) * bytes + (if (compressed) y / 4 else y) * row + z * slice +
        (if (target == 2) face else if (target == 4) layer * 6 + face else layer) * layerPitch
    def raw(x: Int, y: Int, z: Int, layer: Int, face: Int): BigInt = {
      val bx = if (compressed) x / 4 else x; val by = if (compressed) y / 4 else y
      val random =
        new scala.util.Random(0x4c455645L + format * 997 + bx * 31 + by * 173 + z * 453 + layer * 1559 + face * 17117)
      if (format >= 49 && format < 54) {
        val p = (x + 3 * y + z + layer + face) % 5
        if (format == 51 || format == 53)
          (BigInt(0xa7563412L) << 32) | (if (nanDepth && p == 0) BigInt(0x7fc12345L) else bits(p.toFloat / 2.0f - 0.5f))
        else if (format == 49) BigInt((65535L * p) / 4)
        else (BigInt(0xa7) << 24) | BigInt((0xffffffL * p) / 4)
      } else if (finiteFloatColors) {
        (0 until bytes / 4)
          .map { c =>
            bits((x - y + 2 * z + c).toFloat * 1.25f) << (32 * c)
          }
          .foldLeft(BigInt(0))(_ | _)
      } else BigInt(bytes * 8, random)
    }
    def rgba(x: Int, y: Int, z: Int, layer: Int, face: Int): Seq[BigInt] = {
      val data = raw(x, y, z, layer, face)
      if (stencil) Vector(data & 0xff, BigInt(0), BigInt(0), BigInt(1))
      else if (compressed) CompressedImageReference.decode(format, data, x & 3, y & 3)
      else ImageFormatReference.decode(ImageFormatReference.names(format), data)
    }
  }
  private case class Sample(
      u: BigInt = bits(0.4f),
      v: BigInt = bits(0.6f),
      w: BigInt = bits(0.3f),
      linear: Boolean = true,
      wraps: Seq[Int] = Seq(0, 1, 2),
      layer: Int = 0,
      face: Int = 0,
      shadow: Boolean = false,
      function: Int = 3,
      reference: BigInt = bits(0.5f),
      swizzle: Seq[Int] = Seq(3, 2, 5, 0),
      applySwizzle: Boolean = true,
      borderFloat: Seq[BigInt] = Seq.fill(4)(BigInt(0)),
      borderInt: Seq[BigInt] = Seq.fill(4)(BigInt(0)),
      gather: Boolean = false,
      gatherMode: Int = 0,
      gatherComponent: Int = 0,
      gatherOffsets: Seq[Seq[Int]] = Seq.fill(4)(Seq(0, 0, 0)),
      previousMip: Option[(Seq[BigInt], BigInt)] = None
  )
  private def roundUnorm(value: BigInt, bits: Int): BigInt = {
    val max = (1L << bits) - 1; val v = java.lang.Float.intBitsToFloat(value.toInt)
    val x = if (v.isNaN) 0.0 else math.max(0.0, math.min(1.0, v.toDouble))
    TextureFilterReference.bits((Math.rint(x * max).toLong.toDouble / max).toFloat)
  }
  private def clampUnsignedBits(value: BigInt, maximum: Float = 1.0f): BigInt = {
    val f = java.lang.Float.intBitsToFloat(value.toInt)
    TextureFilterReference.bits(if (f.isNaN) 0.0f else math.max(0.0f, math.min(maximum, f)))
  }
  private def clampSignedBits(value: BigInt): BigInt = {
    val f = java.lang.Float.intBitsToFloat(value.toInt)
    TextureFilterReference.bits((if (f.isNaN) 0.0f else math.max(-1.0f, math.min(1.0f, f))))
  }

  /** Linear float through the sRGB8 encode/decode round trip. */
  private def srgbBits(value: BigInt): BigInt = {
    val f = java.lang.Float.intBitsToFloat(value.toInt)
    val l = if (f.isNaN) 0.0 else math.max(0.0, math.min(1.0, f.toDouble))
    val s = if (l <= 0.0031308) l * 12.92 else 1.055 * math.pow(l, 1.0 / 2.4) - 0.055
    val b = Math.rint(s * 255).toInt
    val x = b / 255.0
    val linear = if (x <= 0.04045) x / 12.92 else math.pow((x + 0.055) / 1.055, 2.4)
    TextureFilterReference.bits(linear.toFloat)
  }
  private def roundSnorm8(value: BigInt): BigInt = {
    val f = java.lang.Float.intBitsToFloat(value.toInt)
    val clamped = if (f.isNaN) 0.0f else math.max(-1.0f, math.min(1.0f, f))
    val m = Math.rint(math.abs(clamped.toDouble) * 127).toLong
    TextureFilterReference.bits((if (clamped < 0 && m != 0) -m / 127.0 else m / 127.0).toFloat)
  }
  private def borderColor(i: Image, s: Sample): Seq[BigInt] = {
    val name = ImageFormatReference.names(i.format)
    val kind = ImageFormatReference.format(name).kind
    val floatDefault = (c: Int) => if (c == 3) bits(1.0f) else BigInt(0)
    val intDefault = (c: Int) => if (c == 3) BigInt(1) else BigInt(0)
    if (kind != 0) {
      val m = "([0-9]+)(UI|I)$".r.findFirstMatchIn(name)
      val bits = m.map(_.group(1).toInt).getOrElse(32); val signed = m.exists(_.group(2) == "I")
      val max = if (signed) (BigInt(1) << (bits - 1)) - 1 else (BigInt(1) << bits) - 1
      val min = if (signed) -max - 1 else BigInt(0)
      val channels = matchChannels(name)
      Vector.tabulate(4) { c => if (c < channels) s.borderInt(c).max(min).min(max) else intDefault(c) }
    } else
      name match {
        case "RGBA8" | "RGB8" | "RG8" | "R8" =>
          val channels = matchChannels(name)
          Vector.tabulate(4) { c => if (c < channels) roundUnorm(s.borderFloat(c), 8) else floatDefault(c) }
        case "SRGB8" | "SRGB8_ALPHA8" =>
          val channels = matchChannels(name)
          Vector.tabulate(4) { c =>
            if (c < channels && c < 3) srgbBits(s.borderFloat(c))
            else if (c < channels) clampUnsignedBits(s.borderFloat(c))
            else floatDefault(c)
          }
        case n if n.endsWith("_SNORM") =>
          Vector.tabulate(4) { c => if (c < matchChannels(n)) roundSnorm8(s.borderFloat(c)) else floatDefault(c) }
        case "RGB9_E5" =>
          val maximum = Math.scalb(511.0f, 31 - 15 - 9)
          s.borderFloat.take(3).map(clampUnsignedBits(_, maximum)) :+ floatDefault(3)
        case n if n.contains("32F") =>
          Vector.tabulate(4) { c => if (c < matchChannels(n)) s.borderFloat(c) else floatDefault(c) }
        case "DEPTH_COMPONENT16" | "DEPTH_COMPONENT24" | "DEPTH24_STENCIL8" =>
          Seq(clampUnsignedBits(s.borderFloat(0)), BigInt(0), BigInt(0), bits(1.0f))
        case "DEPTH_COMPONENT32F" | "DEPTH32F_STENCIL8" => Seq(s.borderFloat(0), BigInt(0), BigInt(0), bits(1.0f))
        case _                                          => Vector.tabulate(4)(floatDefault)
      }
  }
  private def matchChannels(name: String): Int = {
    val n = if (name.startsWith("S")) name.drop(1) else name
    if (n.startsWith("RGBA") || n.contains("_ALPHA")) 4
    else if (n.startsWith("RGB")) 3
    else if (n.startsWith("RG")) 2
    else 1
  }
  private class Driver(val d: LevelSampleHarness) {
    zero(d.io); d.reset.poke(true.B); d.clock.step(); d.reset.poke(false.B)
    val memory = new Memory(
      d.io.memoryRequest.bits,
      d.io.memoryResponse.bits,
      d.io.memoryRequest.valid,
      d.io.memoryRequest.ready,
      d.io.memoryResponse.valid,
      d.io.memoryResponse.ready
    )
    var tag = BigInt(0); var lastImage = Image(3); var lastSample = Sample(); var checks = 0
    memory.beforeRequest = r => {
      assert(!r.write && (r.tag == 2 || r.tag == 3 || r.tag == 4));
      if (r.tag != 4) assert(r.address % 64 == 0 && r.mask == (BigInt(1) << 64) - 1)
    }
    def tick(): Unit = { memory.drive(); memory.capture(); d.clock.step() }
    def until(p: => Boolean): Unit = {
      var n = 0; while (!p && n < 20000) { tick(); n += 1 };
      assert(p, s"level sample timeout driver=$this tag=$tag checks=$checks reads=${memory.seen.takeRight(6)}")
    }
    def install(i: Image, translate: BigInt => BigInt = (a: BigInt) => a): Unit = {
      for (plane <- 0 until i.planes; z <- 0 until i.depth; row <- 0 until i.rows; col <- 0 until i.columns) {
        val x = col * (if (i.compressed) 4 else 1); val y = row * (if (i.compressed) 4 else 1)
        val layer = if (i.target == 1 || i.target == 4) plane / (if (i.target == 4) 6 else 1) else 0
        val face = if (i.target == 2) plane else if (i.target == 4) plane % 6 else 0
        val address = i.address(x, y, z, layer, face); val raw = i.raw(x, y, z, layer, face)
        for (b <- 0 until i.bytes) memory.bytes(translate(address + b)) = ((raw >> (8 * b)) & 255).toInt
      }
    }
    def query(
        i: Image,
        s: Sample = Sample(),
        edit: TextureImageLevelSampleRequest => Unit = (_: TextureImageLevelSampleRequest) => ()
    ): Unit = {
      val q = d.io.in.bits; zero(q); tag += 1; lastImage = i; lastSample = s
      identity(q.image.identity); identity(q.image.selected.table.identity); identity(q.sampler.identity)
      q.image.validBinding.poke(true.B); q.image.format.poke(i.format.U); q.image.selected.table.version.poke(1.U)
      q.image.selected.table.base.poke(0x2000.U); q.image.selected.table.limit.poke(0x2080.U)
      val v = q.image.view; v.target.poke(i.target.U); v.allocationBase.poke(i.base.U);
      v.allocationLimit.poke(i.limit.U); v.base.poke(i.base.U)
      v.texWidth.poke(i.width.U); v.texHeight.poke(i.height.U); v.texDepth.poke(i.depth.U); v.layers.poke(i.count.U)
      v.rowPitch.poke(i.row.U); v.slicePitch.poke(i.slice.U); v.layerPitch.poke(i.layerPitch.U)
      v.block4x4.poke(i.compressed.B); v.blockBytes.poke(i.bytes.U)
      q.image.swizzle.version.poke(1.U);
      Seq(q.image.swizzle.r, q.image.swizzle.g, q.image.swizzle.b, q.image.swizzle.a).zip(s.swizzle).foreach {
        case (a, b) => a.poke(b.U)
      }
      q.sampler.validSampler.poke(true.B); val state = q.sampler.state
      val levelFilter = if (s.linear) 1 else 0
      state.minFilter.poke((levelFilter + (if (s.previousMip.nonEmpty) 4 else 0)).U)
      state.magFilter.poke(levelFilter.U)
      state.wrapS.poke(s.wraps(0).U); state.wrapT.poke(s.wraps(1).U); state.wrapR.poke(s.wraps(2).U)
      state.compareEnable.poke(s.shadow.B); state.compareFunction.poke(s.function.U)
      for (c <- 0 until 4) {
        q.sampler.borderFloat(c).poke(s.borderFloat(c).U); q.sampler.borderInt(c).poke(s.borderInt(c).U)
      }
      q.gather.poke(s.gather.B); q.gatherMode.poke(s.gatherMode.U); q.gatherComponent.poke(s.gatherComponent.U)
      for (k <- 0 until 4; a <- 0 until 3) q.gatherOffsets(k)(a).poke(s.gatherOffsets(k)(a).S)
      q.coordinates.zip(Seq(s.u, s.v, s.w)).foreach { case (a, b) => a.poke(b.U) }; q.layer.poke(s.layer.U);
      q.face.poke(s.face.U)
      q.linear.poke(s.linear.B); q.shadow.poke(s.shadow.B); q.reference.poke(s.reference.U);
      s.previousMip.foreach { case (rgba, weight) =>
        q.blendPrevious.poke(true.B)
        q.previous.zip(rgba).foreach { case (c, value) => c.poke(value.U) }
        q.mipWeight.poke(weight.U)
      }
      q.applySwizzle.poke(s.applySwizzle.B); q.tag.poke(tag.U); edit(q)
      d.io.in.valid.poke(true.B); until(d.io.in.ready.peek().litToBoolean); tick(); d.io.in.valid.poke(false.B); zero(q)
    }
    def reference(i: Image, s: Sample): (Seq[BigInt], Int) = {
      if (s.gather) {
        val cubeTarget = i.target == 2 || i.target == 4
        val unique = mutable.Set.empty[(Int, Int, Int, Int)]
        val offsets = s.gatherMode match {
          case 0 => Seq.fill(4)((0, 0))
          case 1 => Seq.fill(4)((s.gatherOffsets(0)(0), s.gatherOffsets(0)(1)))
          case _ => (0 until 4).map(k => (s.gatherOffsets(k)(0), s.gatherOffsets(k)(1)))
        }
        val colors = (0 until 4).map { k =>
          val wrapU = if (cubeTarget) 3 else s.wraps(0); val wrapV = if (cubeTarget) 3 else s.wraps(1)
          val ax = axis(s.u, i.width, wrapU, true, if (cubeTarget) 0 else offsets(k)._1)
          val ay = axis(s.v, i.height, wrapV, true, if (cubeTarget) 0 else offsets(k)._2)
          val (u0, v0) =
            if (s.gatherMode == 2) (ax.first, ay.first)
            else (if ((k & 1) == 1) ax.second else ax.first, if ((k & 2) == 2) ay.second else ay.first)
          val (face, x, y) = if (cubeTarget) cube(s.face, u0, v0, i.width) else (0, u0, v0)
          val outside = !cubeTarget && ((s.wraps(0) == 3 && (x < 0 || x >= i.width)) ||
            (s.wraps(1) == 3 && (y < 0 || y >= i.height)))
          val raw =
            if (outside) borderColor(i, s)
            else { unique += ((face, x, y, 0)); i.rgba(x, y, 0, s.layer, face) }
          if (s.shadow)
            Vector(
              comparison(s.reference, raw(0), s.function, !ImageFormatReference.names(i.format).contains("32F")),
              BigInt(0),
              BigInt(0),
              bits(1.0f)
            )
          else raw
        }
        val component = if (s.shadow) 0 else s.gatherComponent
        val order = if (s.gatherMode == 2) Seq(0, 1, 2, 3) else Seq(2, 3, 1, 0)
        return (order.map(k => colors(k)(component)), unique.size)
      }
      val mode = if (i.target == 2 || i.target == 4) { if (s.linear) 3 else 1 }
      else -1
      val axes = Seq(
        axis(s.u, i.width, if (mode < 0) s.wraps(0) else mode, s.linear),
        axis(s.v, i.height, if (mode < 0) s.wraps(1) else mode, s.linear),
        if (i.target == 3) axis(s.w, i.depth, s.wraps(2), s.linear) else Axis(0, 0, 0)
      )
      val unique = mutable.Set.empty[(Int, Int, Int, Int)];
      val colors = (0 until 8).map { tap =>
        val selected = (0 until 3).forall { a =>
          a == 2 && i.target != 3 || ((axes(a).weight != 0 || (tap & (1 << a)) == 0) && (axes(a).weight != bits(
            1.0f
          ) || (tap & (1 << a)) != 0))
        }
        if ((!s.linear && tap != 0) || (i.target != 3 && tap >= 4) || !selected) Seq.fill(4)(BigInt(0))
        else {
          val xyz = axes.zipWithIndex.map { case (a, n) => if ((tap & (1 << n)) == 0) a.first else a.second }
          val (face, x, y) =
            if (i.target == 2 || i.target == 4) cube(s.face, xyz(0), xyz(1), i.width) else (s.face, xyz(0), xyz(1))
          val outside = i.target != 2 && i.target != 4 && ((s.wraps(0) == 3 && (x < 0 || x >= i.width)) ||
            (s.wraps(1) == 3 && (y < 0 || y >= i.height)) ||
            (i.target == 3 && s.wraps(2) == 3 && (xyz(2) < 0 || xyz(2) >= i.depth)))
          if (outside) {
            val border = borderColor(i, s)
            if (s.shadow)
              Seq(
                comparison(s.reference, border(0), s.function, i.format != 51 && i.format != 53),
                BigInt(0),
                BigInt(0),
                bits(1.0f)
              )
            else border
          } else {
            unique += ((face, x, y, xyz(2))); val color = i.rgba(x, y, xyz(2), s.layer, face)
            if (s.shadow)
              Seq(
                comparison(s.reference, color(0), s.function, i.format != 51 && i.format != 53),
                BigInt(0),
                BigInt(0),
                bits(1.0f)
              )
            else color
          }
        }
      }
      val level = filter(colors, axes.map(_.weight), if (!s.linear) 0 else if (i.target == 3) 3 else 2)
      val result = s.previousMip.fold(level) { case (previous, weight) =>
        filter(Seq(previous, level), Seq(weight), 1)
      }
      val options = result ++ Seq(BigInt(0), if (i.kind == 0 || s.shadow) bits(1.0f) else BigInt(1))
      (if (s.applySwizzle) s.swizzle.map(options) else result, unique.size)
    }
    def check(status: Int = 0, source: Int = 0, fault: Option[BigInt] = None): Unit = {
      until(d.io.out.valid.peek().litToBoolean); val out = d.io.out.bits
      withClue(s"tag=$tag format=${lastImage.format} target=${lastImage.target} sample=$lastSample ") {
        out.status.expect(status.U); out.tag.expect(tag.U); out.faultSource.expect(source.U);
        out.faultAddressValid.expect(fault.nonEmpty.B); out.faultAddress.expect(fault.getOrElse(BigInt(0)).U)
        if (status == 0) {
          val (expected, taps) = reference(lastImage, lastSample)
          val actual = out.rgba.map(_.peek().litValue).toVector
          assert(
            actual == expected,
            s"RGBA mismatch tag=$tag image=$lastImage sample=$lastSample actual=${actual.map(_.toString(16))} expected=${expected.map(_.toString(16))}"
          )
          out.uniqueTaps.expect(taps.U); out.colorType.expect((if (lastSample.shadow) 0 else lastImage.kind).U)
        } else { out.rgba.foreach(_.expect(0.U)); out.colorType.expect(0.U) }
      }
      assert(memory.pending.isEmpty && memory.reply.isEmpty); val held = out.peek().litValue
      d.io.cancel.poke(true.B); d.io.invalidate.poke(true.B)
      for (_ <- 0 until 3) { tick(); assert(out.peek().litValue == held); d.io.in.ready.expect(false.B) }
      d.io.out.ready.poke(true.B); tick(); d.io.out.ready.poke(false.B); d.io.cancel.poke(false.B);
      d.io.invalidate.poke(false.B); d.io.busy.expect(false.B); checks += 1
    }
  }
  it should "map every cube edge orientation and corner deterministically across every extent" in {
    simulate(new CubeTapHarness) { d =>
      var cases = 0
      def check(face: Int, x: Int, y: Int, n: Int): Unit = {
        d.io.face.poke(face.U); d.io.x.poke(x.S); d.io.y.poke(y.S); d.io.n.poke(n.U); d.clock.step()
        val (f, a, b) = cube(face, x, y, n); d.io.out.face.expect(f.U); d.io.out.x.expect(a.U); d.io.out.y.expect(b.U);
        cases += 1
      }
      for (n <- Seq(1, 2, 3, 7, 53, 256, 16383); face <- 0 until 6; k <- Seq(0, n / 2, n - 1).distinct) {
        for ((x, y) <- Seq((-1, k), (n, k), (k, -1), (k, n), (-1, -1), (-1, n), (n, -1), (n, n))) check(face, x, y, n)
      }
      for (n <- 1 until 16384) {
        val k = n / 3;
        val (x, y) = n % 4 match { case 0 => (-1, k); case 1 => (n, k); case 2 => (k, -1); case _ => (k, n) };
        check(n % 6, x, y, n)
      }
      info(
        s"CUBE_TAP_REMAP queries=$cases faces6=true edgeOrientations24=true everyExtent16383=true integerDirectionProjectionOracle=true cornersChooseAvailableCurrentFaceSample=true"
      )
    }
  }
  it should "sample all storage kinds and filter every supported format before applying image swizzle" in {
    simulate(new LevelSampleHarness()) { d =>
      val t = new Driver(d)
      for (format <- 0 until 65) {
        val i = Image(format, target = if (format >= 49) format % 3 else format % 4); t.install(i)
        t.query(i, Sample(linear = false, layer = if (i.target == 1) 2 else 0, face = if (i.target == 2) 5 else 0));
        t.check()
      }
      for (
        format <- 0 until 64
        if (format >= 54 || ImageFormatReference.format(ImageFormatReference.names(format)).filterable);
        target <- 0 to 3 if !(format >= 54 && target == 3); mode <- 0 to 2
      ) {
        val i = Image(format, target); t.install(i);
        val s = Sample(
          wraps = Seq(mode, (mode + 1) % 3, (mode + 2) % 3),
          u = bits(if (mode == 0) -0.2f else if (mode == 1) 1.2f else 0.4f),
          layer = if (target == 1) 2 else 0,
          face = if (target == 2) (format + mode) % 6 else 0,
          applySwizzle = mode != 2
        )
        t.query(i, s); t.check()
      }
      info(
        s"LEVEL_SAMPLE_FORMATS queries=${t.checks} nearestFormats65=true everyFilterableFormat=true NPOT7x5=true targets4=true wraps3=true scalarFP32Weights=true decodedBeforeFilter=true postFilterOrDeferredSwizzle=true noDescriptorReread=true"
      )
    }
  }
  it should "sample the transparent-black border outside clamp-to-border images" in {
    simulate(new LevelSampleHarness()) { d =>
      val t = new Driver(d)
      val edges = Seq(
        (-0.2f, 0.4f),
        (1.2f, 0.4f),
        (0.4f, -0.2f),
        (0.4f, 1.2f),
        (-0.2f, -0.2f),
        (1.2f, 1.2f),
        (-0.1f, 0.5f),
        (0.5f, 1.1f)
      )
      for (format <- Seq(3, 8); target <- Seq(0, 1); linear <- Seq(false, true)) {
        val i = Image(format, target = target); t.install(i)
        for ((u, v) <- edges) {
          t.query(
            i,
            Sample(u = bits(u), v = bits(v), linear = linear, wraps = Seq(3, 3, 3), layer = if (target == 1) 2 else 0)
          );
          t.check()
        }
      }
      for (format <- Seq(TextureImageFormat.id("R32UI"), TextureImageFormat.id("RGBA16I"))) {
        val i = Image(format, target = 0); t.install(i)
        for ((u, v) <- edges) {
          t.query(i, Sample(u = bits(u), v = bits(v), linear = false, wraps = Seq(3, 3, 3))); t.check()
        }
      }
      val volume = Image(3, target = 3); t.install(volume)
      for (w <- Seq(-0.2f, 0.5f, 1.2f)) {
        t.query(volume, Sample(u = bits(0.4f), v = bits(0.4f), w = bits(w), linear = true, wraps = Seq(3, 3, 3)));
        t.check()
      }
      // Interior clamp-to-border taps match ordinary clamping.
      val interior = Image(3); t.install(interior)
      for (mode <- Seq(1, 3)) {
        t.query(interior, Sample(u = bits(0.4f), v = bits(0.6f), linear = true, wraps = Seq(mode, mode, mode)));
        t.check()
      }
      // Comparison samplers compare the zero border depth.
      for (format <- Seq(49, 51, 52)) {
        val i = Image(format); t.install(i)
        for (function <- Seq(1, 3, 4, 6)) {
          t.query(
            i,
            Sample(
              u = bits(-0.2f),
              v = bits(0.6f),
              linear = false,
              wraps = Seq(3, 3, 3),
              shadow = true,
              function = function
            )
          );
          t.check()
        }
      }
      info(
        s"LEVEL_SAMPLE_BORDER queries=${t.checks} transparentBlack=true targets2DArray3D=true mixedInteriorEdges=true integerFormats=true comparisonDepthZero=true"
      )
    }
  }
  it should "sample configured clamp-to-border colors in the texture's component type" in {
    simulate(new LevelSampleHarness()) { d =>
      val t = new Driver(d)
      val floats = Seq(bits(0.25f), bits(-0.5f), bits(1.5f), bits(0.5f))
      val ints = Seq(BigInt(0x1ff), BigInt(0x80000001L), BigInt(7), BigInt(0))
      for (name <- Seq("RGBA8", "R8_SNORM", "R32F", "SRGB8", "DEPTH_COMPONENT16", "RGBA8UI")) {
        val i = Image(TextureImageFormat.id(name)); t.install(i)
        t.query(
          i,
          Sample(
            u = bits(-0.2f),
            v = bits(0.6f),
            linear = false,
            wraps = Seq(3, 3, 3),
            borderFloat = floats,
            borderInt = ints
          )
        );
        t.check()
      }
      val rgba8 = Image(TextureImageFormat.id("RGBA8")); t.install(rgba8)
      for ((u, v) <- Seq((-0.1f, 0.3f), (0.5f, -0.1f), (1.1f, 0.5f))) {
        t.query(rgba8, Sample(u = bits(u), v = bits(v), linear = true, wraps = Seq(3, 3, 3), borderFloat = floats));
        t.check()
      }
      val sharedExponent = Image(TextureImageFormat.id("RGB9_E5")); t.install(sharedExponent)
      val sharedColors = Seq(
        Seq(-0.0f, 0.37f, 70000.0f, 0.5f),
        Seq(Float.NaN, Float.PositiveInfinity, 65408.0f, -0.5f),
        Seq(-1.0f, java.lang.Float.MIN_VALUE, 65407.5f, 0.0f)
      )
      for (color <- sharedColors) {
        t.query(
          sharedExponent,
          Sample(u = bits(-0.2f), v = bits(0.6f), linear = false, wraps = Seq(3, 3, 3), borderFloat = color.map(bits))
        )
        t.check()
      }
      val volume = Image(TextureImageFormat.id("RGBA8"), target = 3); t.install(volume)
      for (w <- Seq(-0.2f, 1.2f)) {
        t.query(
          volume,
          Sample(u = bits(0.4f), v = bits(0.4f), w = bits(w), linear = true, wraps = Seq(3, 3, 3), borderFloat = floats)
        );
        t.check()
      }
      val depth = Image(TextureImageFormat.id("DEPTH_COMPONENT16")); t.install(depth)
      for (function <- Seq(1, 3, 4); borderDepth <- Seq(0.25f, -0.0f)) {
        t.query(
          depth,
          Sample(
            u = bits(-0.2f),
            v = bits(0.6f),
            linear = false,
            wraps = Seq(3, 3, 3),
            shadow = true,
            function = function,
            borderFloat = Seq(bits(borderDepth), BigInt(0), BigInt(0), bits(1.0f))
          )
        );
        t.check()
      }
      info(
        s"LEVEL_SAMPLE_BORDER_COLOR queries=${t.checks} unorm8=true snorm8=true fp32=true srgb=true depth16=true rgb9e5=true volume=true integerClamp=true linearEdge=true comparison=true"
      )
    }
  }
  it should "gather in textureGather, single-offset and per-tap-offset modes" in {
    simulate(new LevelSampleHarness()) { d =>
      val t = new Driver(d)
      val formats =
        Seq(TextureImageFormat.id("RGBA8"), TextureImageFormat.id("R8_SNORM"), TextureImageFormat.id("R32UI"))
      val zero = Seq.fill(4)(Seq(0, 0, 0))
      val single = Seq((0, 0), (1, 0), (-1, 0), (0, 1), (0, -1), (-8, 7), (7, -8), (-3, 3))
      val perTap = Seq(
        zero,
        Seq(Seq(1, 0, 0), Seq(-1, 0, 0), Seq(0, 1, 0), Seq(0, -1, 0)),
        Seq(Seq(-8, 7, 0), Seq(7, -8, 0), Seq(-3, -3, 0), Seq(3, 3, 0))
      )
      val wraps4 = Seq(Seq(0, 0, 0), Seq(1, 1, 0), Seq(2, 2, 0), Seq(3, 3, 0))
      def gather(
          i: Image,
          mode: Int,
          comp: Int,
          wrap: Seq[Int],
          offs: Seq[Seq[Int]],
          shadow: Boolean = false,
          function: Int = 3,
          reference: BigInt = bits(0.5f),
          layer: Int = 0,
          face: Int = 0,
          u: Float = 0.33f,
          v: Float = 0.61f,
          border: Seq[BigInt] = Seq.fill(4)(BigInt(0))
      ): Unit = {
        t.query(
          i,
          Sample(
            u = bits(u),
            v = bits(v),
            linear = false,
            wraps = wrap,
            layer = layer,
            face = face,
            shadow = shadow,
            function = function,
            reference = reference,
            gather = true,
            gatherMode = mode,
            gatherComponent = comp,
            gatherOffsets = offs,
            borderFloat = border,
            applySwizzle = false
          )
        )
        t.check()
      }
      for (format <- formats) {
        val i = Image(format); t.install(i)
        for (comp <- 0 until 4; wrap <- wraps4) gather(i, 0, comp, wrap, zero)
        for (comp <- 0 until 4; wrap <- wraps4; off <- single)
          gather(i, 1, comp, wrap, Seq(Seq(off._1, off._2, 0), Seq(0, 0, 0), Seq(0, 0, 0), Seq(0, 0, 0)))
        for (comp <- 0 until 4; wrap <- wraps4; offs <- perTap) gather(i, 2, comp, wrap, offs)
      }
      val rgba8 = Image(TextureImageFormat.id("RGBA8")); t.install(rgba8)
      val border = Seq(bits(0.25f), bits(-0.5f), bits(1.5f), bits(0.5f))
      for (mode <- 0 to 2; u <- Seq(0.02f, 0.98f); v <- Seq(0.02f, 0.98f))
        gather(
          rgba8,
          mode,
          1,
          Seq(3, 3, 0),
          if (mode == 2) Seq(Seq(-1, 0, 0), Seq(0, -1, 0), Seq(1, 0, 0), Seq(0, 1, 0)) else zero,
          u = u,
          v = v,
          border = border
        )
      val array = Image(TextureImageFormat.id("RGBA8"), target = 1); t.install(array)
      for (mode <- 0 to 2; comp <- 0 until 4) {
        val offs =
          if (mode == 2) Seq(Seq(0, 0, 0), Seq(1, 0, 0), Seq(0, 1, 0), Seq(1, 1, 0))
          else if (mode == 1) Seq(Seq(1, 0, 0), Seq(0, 0, 0), Seq(0, 0, 0), Seq(0, 0, 0))
          else zero
        gather(array, mode, comp, Seq(0, 2, 0), offs, layer = 2)
      }
      val depthFormats =
        Seq("DEPTH_COMPONENT16", "DEPTH_COMPONENT24", "DEPTH_COMPONENT32F", "DEPTH24_STENCIL8", "DEPTH32F_STENCIL8")
      for (
        name <- depthFormats; target <- 0 to 1; mode <- 0 to 2; function <- 0 until 8;
        reference <- Seq(bits(0.25f), bits(0.75f));
        wrap <- Seq(Seq(0, 0, 0), Seq(1, 1, 0), Seq(3, 3, 0))
      ) {
        val img = Image(TextureImageFormat.id(name), target = target); t.install(img)
        val offs =
          if (mode == 2) Seq(Seq(1, 0, 0), Seq(-1, 0, 0), Seq(0, 1, 0), Seq(0, -1, 0))
          else if (mode == 1) Seq(Seq(1, -1, 0), Seq(0, 0, 0), Seq(0, 0, 0), Seq(0, 0, 0))
          else zero
        gather(
          img,
          mode,
          2,
          wrap,
          offs,
          shadow = true,
          function = function,
          reference = reference,
          layer = if (target == 1) 2 else 0
        )
      }
      val cubeUvs = Seq(
        (0.4f, 0.6f),
        (0f, 0.5f),
        (1f, 0.5f),
        (0.5f, 0f),
        (0.5f, 1f),
        (0f, 0f),
        (1f, 1f),
        (-0.2f, 0.5f),
        (1.2f, 0.5f)
      )
      for (
        format <- Seq(
          TextureImageFormat.id("RGBA8"),
          TextureImageFormat.id("R8_SNORM"),
          TextureImageFormat.id("R32UI")
        );
        w <- Seq(1, 7); face <- 0 until 6; (u, v) <- cubeUvs; comp <- 0 until 4
      ) {
        val img = Image(format, target = 2, w = w); t.install(img)
        gather(img, 0, comp, Seq(0, 0, 0), zero, face = face, u = u, v = v)
      }
      val cubeArrayImg = Image(TextureImageFormat.id("RGBA8"), target = 4, w = 7, layers = 3); t.install(cubeArrayImg)
      for (layer <- 0 until 3; face <- 0 until 6; (u, v) <- cubeUvs.take(5); comp <- 0 until 4)
        gather(cubeArrayImg, 0, comp, Seq(0, 0, 0), zero, layer = layer, face = face, u = u, v = v)
      for (
        name <- Seq("DEPTH_COMPONENT16", "DEPTH_COMPONENT32F"); w <- Seq(1, 7); face <- 0 until 6;
        (u, v) <- cubeUvs.take(5);
        function <- 0 until 8; reference <- Seq(bits(0.25f), bits(0.75f))
      ) {
        val img = Image(TextureImageFormat.id(name), target = 2, w = w); t.install(img)
        gather(
          img,
          0,
          2,
          Seq(0, 0, 0),
          zero,
          shadow = true,
          function = function,
          reference = reference,
          face = face,
          u = u,
          v = v
        )
      }
      val cubeArrayDepth = Image(TextureImageFormat.id("DEPTH_COMPONENT16"), target = 4, w = 7, layers = 2);
      t.install(cubeArrayDepth)
      for (
        layer <- 0 until 2; face <- 0 until 6; (u, v) <- cubeUvs.take(5); function <- 0 until 4;
        reference <- Seq(bits(0.25f))
      )
        gather(
          cubeArrayDepth,
          0,
          0,
          Seq(0, 0, 0),
          zero,
          shadow = true,
          function = function,
          reference = reference,
          layer = layer,
          face = face,
          u = u,
          v = v
        )
      for (
        (img, s) <- Seq(
          (Image(TextureImageFormat.id("RGBA8"), target = 3), Sample(gather = true)),
          (Image(TextureImageFormat.id("RGBA8")), Sample(gather = true, gatherMode = 3)),
          (
            Image(TextureImageFormat.id("RGBA8")),
            Sample(gather = true, gatherOffsets = Seq(Seq(1, 0, 0), Seq(0, 0, 0), Seq(0, 0, 0), Seq(0, 0, 0)))
          ),
          (
            Image(TextureImageFormat.id("RGBA8")),
            Sample(
              gather = true,
              gatherMode = 1,
              gatherOffsets = Seq(Seq(0, 0, 0), Seq(1, 0, 0), Seq(0, 0, 0), Seq(0, 0, 0))
            )
          ),
          (
            Image(TextureImageFormat.id("RGBA8")),
            Sample(
              gather = true,
              gatherMode = 2,
              gatherOffsets = Seq(Seq(0, 0, 1), Seq(0, 0, 0), Seq(0, 0, 0), Seq(0, 0, 0))
            )
          ),
          (
            Image(TextureImageFormat.id("RGBA8")),
            Sample(
              gather = true,
              gatherMode = 2,
              gatherOffsets = Seq(Seq(8, 0, 0), Seq(0, 0, 0), Seq(0, 0, 0), Seq(0, 0, 0))
            )
          ),
          (
            Image(TextureImageFormat.id("RGBA8"), target = 2),
            Sample(
              gather = true,
              gatherMode = 1,
              gatherOffsets = Seq(Seq(1, 0, 0), Seq(0, 0, 0), Seq(0, 0, 0), Seq(0, 0, 0))
            )
          ),
          (
            Image(TextureImageFormat.id("RGBA8"), target = 4),
            Sample(
              gather = true,
              gatherMode = 2,
              gatherOffsets = Seq(Seq(1, 0, 0), Seq(0, 0, 0), Seq(0, 0, 0), Seq(0, 0, 0))
            )
          )
        )
      ) {
        t.install(img); t.query(img, s); t.check(5, source = 4)
      }
      info(
        s"LEVEL_SAMPLE_GATHER queries=${t.checks} modes3=true cornerOrder=true offsetFootprint=true " +
          s"perTapFirstTexel=true unormSrgbInteger=true targets2DArrayCube=true borderColor=true shadowGather=true cubeGather=true cubeArrayGather=true rejectedInvalidModes=true"
      )
    }
  }
  it should "sample floating cube arrays with seamless edges across layers" in {
    simulate(new LevelSampleHarness()) { d =>
      val t = new Driver(d)
      for (format <- Seq(3, 2, 8); n <- Seq(1, 7)) {
        val i = Image(format, target = 4, w = n, layers = 3); t.install(i)
        for (
          layer <- 0 until 3; face <- 0 until 6;
          (u, v) <- Seq((0f, 0.37f), (1f, 0.37f), (0.37f, 0f), (0.37f, 1f), (0f, 0f), (1f, 1f), (0.4f, 0.6f))
        ) {
          t.query(i, Sample(u = bits(u), v = bits(v), layer = layer, face = face, swizzle = Seq(0, 1, 2, 3))); t.check()
        }
      }
      val i = Image(3, target = 4, w = 7, layers = 3); t.install(i)
      val before = t.memory.seen.size
      t.query(i, Sample(layer = 3, face = 0)); t.check(5, source = 4)
      assert(t.memory.seen.size == before)
      info(
        s"LEVEL_SAMPLE_CUBE_ARRAY queries=${t.checks} layers3=true faces6=true seamlessEdges=true formats3=true layerBounds=true"
      )
    }
  }
  it should "filter seamless cube edges and permitted corner samples across all faces including compressed sRGB" in {
    simulate(new LevelSampleHarness()) { d =>
      val t = new Driver(d)
      for (format <- Seq(3, 8, 54, 59); n <- Seq(1, 7)) {
        val i = Image(format, target = 2, w = n); t.install(i)
        for (
          face <- 0 until 6;
          (u, v) <- Seq((0f, 0.37f), (1f, 0.37f), (0.37f, 0f), (0.37f, 1f), (0f, 0f), (0f, 1f), (1f, 0f), (1f, 1f))
        ) {
          t.query(i, Sample(u = bits(u), v = bits(v), face = face, swizzle = Seq(0, 1, 2, 3))); t.check()
        }
      }
      info(
        s"LEVEL_SAMPLE_CUBE queries=${t.checks} allFacesEdgesAndCorners=true sizes1And7=true sRGBAndETC2EACBeforeFilter=true uniqueTexelAliasing=true"
      )
    }
  }
  it should "compare every depth format with every GXS1 function before filtering and swizzling" in {
    simulate(new LevelSampleHarness()) { d =>
      val t = new Driver(d)
      for (format <- 49 to 53; nan <- (if (format == 51 || format == 53) Seq(false, true) else Seq(false))) {
        val i = Image(format, target = format % 3, nanDepth = nan); t.install(i)
        for (
          function <- 0 until 8;
          ref <- Seq(-2f, 0f, 0.5f, 1f, 2f, Float.NegativeInfinity, Float.PositiveInfinity, Float.NaN);
          linear <- Seq(false, true)
        ) {
          t.query(
            i,
            Sample(
              shadow = true,
              function = function,
              reference = bits(ref),
              linear = linear,
              layer = if (i.target == 1) 2 else 0,
              face = if (i.target == 2) 4 else 0,
              swizzle = Seq(0, 5, 4, 3)
            )
          );
          t.check()
        }
      }
      info(
        s"LEVEL_SAMPLE_SHADOW queries=${t.checks} depthFormats5=true GXS1Functions8=true fixedReferenceClamped=true floatingReferenceUnclamped=true NaNReferenceAndDepthUnordered=true compareBeforePCFFilter=true postFilterSwizzle=true"
      )
    }
  }
  it should "filter FP32 colors and depth across texels and mip levels" in {
    simulate(new LevelSampleHarness()) { d =>
      val t = new Driver(d)
      for (format <- Seq(29, 31, 33, 35, 51, 53)) {
        val image = Image(format, w = 2, h = 2, finiteFloatColors = format < 49)
        t.install(image)
        val sample = Sample(u = bits(0.375f), v = bits(0.625f), applySwizzle = false)
        val previous = Seq(-2.0f, 1.25f, 3.0f, 1.0f).map(bits)
        t.query(image, sample); t.check()
        t.query(image, sample.copy(previousMip = Some((previous, bits(0.25f))))); t.check()
        t.query(image, sample.copy(linear = false, previousMip = Some((previous, bits(0.75f))))); t.check()
      }
      info(s"LEVEL_SAMPLE_FP32 queries=${t.checks} colorFormats4=true depthFormats2=true bilinear=true mipLinear=true")
    }
  }
  it should "prune zero-weight taps retain required faults and drain coordinate data and filtering work" in {
    simulate(new LevelSampleHarness()) { d =>
      val t = new Driver(d); val i = Image(34); t.install(i)
      val s = Sample(swizzle = Seq.fill(4)(5)); val badLine = i.address(2, 3) & ~BigInt(63)
      t.memory.faultAt = Set(badLine); t.query(i, s); t.check(3, source = 2, fault = Some(badLine));
      t.memory.faultAt = Set.empty
      t.memory.faultAt = Set(badLine); t.query(i, s.copy(u = bits(0.5f), v = bits(0.5f))); t.check();
      t.memory.faultAt = Set.empty
      for (
        edit <- Seq[TextureImageLevelSampleRequest => Unit](
          _.coordinates(0).poke(0x7fc12345L.U),
          _.face.poke(0x10000000L.U),
          _.layer.poke(0xffffffffL.U)
        )
      ) {
        val before = t.memory.seen.size; t.query(i, s, edit); t.check(5, source = 4);
        assert(t.memory.seen.size == before)
      }
      for (invalid <- Seq(Image(26), Image(54, target = 3), Image(49, target = 3))) {
        t.install(invalid); val before = t.memory.seen.size
        t.query(invalid, s); t.check(6, source = 3); assert(t.memory.seen.size == before)
      }
      val beforeMismatch = t.memory.seen.size; t.query(i, s.copy(shadow = true)); t.check(6, source = 3);
      assert(t.memory.seen.size == beforeMismatch)
      t.install(i)
      t.memory.holdRequests = true; t.query(i, s); t.until(d.io.memoryRequest.valid.peek().litToBoolean)
      val offered = d.io.memoryRequest.bits.peek().litValue; d.io.cancel.poke(true.B)
      for (_ <- 0 until 13) {
        t.tick(); assert(d.io.memoryRequest.bits.peek().litValue == offered); d.io.out.valid.expect(false.B)
      }
      t.memory.holdRequests = false; t.check(4)
      var cancelled = 0; var held = 0
      for (cut <- (0 until 64) ++ Seq(96, 128, 256, 512, 1024)) {
        t.query(i, s); for (_ <- 0 until cut if !d.io.out.valid.peek().litToBoolean) t.tick()
        val complete = d.io.out.valid.peek().litToBoolean; d.io.cancel.poke(true.B); t.check(if (complete) 0 else 4)
        if (complete) held += 1 else cancelled += 1
      }
      assert(cancelled > 0 && held > 0); t.query(i, s); t.check()
      info(
        s"LEVEL_SAMPLE_DRAIN cuts69=true cancelled=$cancelled held=$held requiredLateTapFaultNotMaskedByConstantSwizzle=true zeroWeightNeighborNotRead=true fullWidthCoordinatesAndSelectors=true heldDataOffer13=true allChildrenDrained=true healthyReuse=true"
      )
    }
  }
  it should "translate selected data pages and report a late denied page without descriptor memory access" in {
    simulate(new LevelSampleHarness(translated = true)) { d =>
      val t = new Driver(d); val i = Image(34, w = 7, h = 5, base = 0x100ffc)
      val root = BigInt(0x80000); val pt = BigInt(0x90000); t.memory.putWord(root, (pt >> 12) << 10 | 1)
      def pa(a: BigInt): BigInt = if (a < 0x101000) BigInt(0x60000) + (a & 4095) else BigInt(0x70000) + (a & 4095)
      def map(vpn: Int, physical: BigInt, flags: Int = 0x43): Unit =
        t.memory.putWord(pt + vpn * 4, (physical >> 12) << 10 | flags)
      map(0x100, 0x60000); map(0x101, 0x70000); d.io.satp.poke(((BigInt(1) << 31) | (root >> 12)).U); t.install(i, pa)
      val s = Sample(u = bits(0.0f), v = bits(0.0f), linear = false, wraps = Seq(1, 1, 1)); t.query(i, s); t.check()
      map(0x101, 0x70000, 0x49); zero(d.io.flush.bits); d.io.flush.valid.poke(true.B); t.tick();
      d.io.flush.valid.poke(false.B)
      val before = t.memory.seen.size; t.query(i, s); t.check(3, source = 2, fault = Some(BigInt(0x101000)))
      assert(!t.memory.seen.drop(before).exists(r => r.tag != 4 && r.address == 0x70000))
      map(0x101, 0x70000); d.io.flush.valid.poke(true.B); t.tick(); d.io.flush.valid.poke(false.B); t.query(i, s);
      t.check()
      info(
        "LEVEL_SAMPLE_VM realSv32=true unmappedDescriptors=true crossPageTexel=true noncontiguousPhysicalPages=true secondPageDeniedBeforePhysicalRead=true virtualFaultAddress=true flushRecovery=true"
      )
    }
  }
}
