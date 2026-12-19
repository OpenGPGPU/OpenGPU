package opengpu.graphics

import chisel3._
import chisel3.util.{Decoupled, RegEnable, Valid}
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec
import scala.util.Random

private class GuardLimitHarness extends Module {
  val io = IO(new Bundle {
    val viewport = Input(new Fp32ViewportState)
    val w = Input(UInt(32.W))
    val guard = Output(new RasterGuardBand)
    val limits = Output(Vec(2, UInt(32.W)))
  })
  io.guard := RasterGuardBand(io.viewport, Fp32ViewportConfig(maxWidth = 65535, maxHeight = 32768, subPixelBits = 10))
  for (i <- 0 until 2) io.limits(i) := RasterGuardBand.limit(io.w, io.guard.shift(i))
}

private class GuardRasterHarness(p: VertexShaderStageConfig, g: GraphicsConfig) extends Module {
  val io = IO(new Bundle {
    val in = Flipped(Decoupled(new AssembledPrimitive(p)))
    val viewport = Input(new Fp32ViewportState)
    val settings = Input(new Fp32RasterState)
    val linear = Input(UInt((4 * p.varyings).W))
    val cancel = Input(Bool())
    val window = Valid(new WindowPrimitive(p))
    val out = Decoupled(new Fp32RasterizedQuad(p, g))
    val busy = Output(Bool())
    val clipDone = Valid(new PrimitiveClipCompletion)
    val viewDone = Valid(new ViewportCompletion)
    val rasterDone = Valid(new Fp32TriangleRasterCompletion)
  })
  val config = Fp32ViewportConfig(subPixelBits = g.subPixelBits)
  val clip = Module(new PrimitiveClipStage(p, rasterGuard = true))
  val view = Module(new Fp32ViewportStage(p, config))
  val raster = Module(new Fp32PrimitiveRasterStage(p, g, interpolationContexts = 2))
  val viewport = RegEnable(io.viewport, io.in.fire)
  val settings = RegEnable(io.settings, io.in.fire)
  io.busy := clip.io.busy || view.io.busy || raster.io.busy
  clip.io.cancel := io.cancel
  view.io.cancel := io.cancel
  raster.io.cancel := io.cancel
  clip.io.in <> io.in
  clip.io.guard.get := RasterGuardBand(io.viewport, config)
  clip.io.linearMask := io.linear
  view.io.in.valid := clip.io.out.valid
  clip.io.out.ready := view.io.in.ready
  view.io.in.bits.clipped := clip.io.out.bits
  view.io.in.bits.viewport := viewport
  io.window.valid := view.io.out.fire
  io.window.bits := view.io.out.bits
  raster.io.in.valid := view.io.out.valid
  view.io.out.ready := raster.io.in.ready
  raster.io.in.bits := 0.U.asTypeOf(raster.io.in.bits)
  raster.io.in.bits.primitive := view.io.out.bits
  raster.io.in.bits.state := settings
  raster.io.in.bits.linearMask := view.io.out.bits.clipped.linearMask
  io.out <> raster.io.out
  clip.io.completion.ready := true.B
  view.io.completion.ready := true.B
  raster.io.completion.ready := true.B
  io.clipDone.valid := clip.io.completion.fire
  io.clipDone.bits := clip.io.completion.bits
  io.viewDone.valid := view.io.completion.fire
  io.viewDone.bits := view.io.completion.bits
  io.rasterDone.valid := raster.io.completion.fire
  io.rasterDone.bits := raster.io.completion.bits
}

class RasterGuardBandSpec extends AnyFlatSpec {
  import Fp32ViewportReference._

  it should "bound each viewport axis and scale normal and subnormal W without rounding" in {
    simulate(new GuardLimitHarness) { d =>
      PointLineReference.zero(d.io)
      val v = d.io.viewport
      v.x.poke((-32768).S); v.y.poke(32767.S)
      val extents = ((0 until 16).flatMap(k => Seq(1 << k, (2 << k) - 1)) :+ Int.MaxValue).distinct
      for ((width, height) <- extents.zip(extents.reverse)) {
        v.extentX.poke(width.U); v.extentY.poke(height.U)
        d.io.guard.enabled.expect(true.B)
        val sizes = Seq(width.min(65535), height.min(32768))
        for ((size, i) <- sizes.zipWithIndex) {
          val k = Integer.numberOfLeadingZeros(size) - 13
          d.io.guard.shift(i).expect(k.U)
          val radius = (1L << k) * size / 2
          assert(radius >= (1 << 17) && radius < (1 << 18))
          for (
            word <- Seq(
              0,
              1,
              3,
              0x3fffff,
              0x400000,
              0x7fffff,
              0x800000,
              0x3f800001,
              0x7f7fffff,
              ((254 - k) << 23) | 0x12345,
              (255 - k) << 23
            );
            sign <- Seq(0L, 0x80000000L)
          ) {
            val raw = BigInt(word | sign)
            val limit = math.min(Math.scalb(math.abs(number(raw)), k), java.lang.Float.MAX_VALUE.toDouble)
            d.io.w.poke(raw.U)
            d.io.limits(i).expect((fp(limit) | sign).U)
          }
        }
      }
      v.x.poke(32768.S); d.io.guard.enabled.expect(false.B)
      v.x.poke(0.S); v.y.poke((-32769).S); d.io.guard.enabled.expect(false.B)
      v.y.poke(0.S); v.extentX.poke(0.U); d.io.guard.enabled.expect(false.B)
    }
  }

  it should "round a four-product line intersection numerator only after cancellation" in {
    simulate(new GuardIntersectionNumerator) { d =>
      PointLineReference.zero(d.io)
      d.reset.poke(true.B); d.clock.step(); d.reset.poke(false.B)
      def check(values: Seq[E], cancel: Int = -1): Int = {
        val operands = values match {
          case Seq(a, b, c, d) => Seq(a, c, E(), E(), b, d)
          case other           => other
        }
        val Seq((a, ad), (b, bd), (c, cd), (e, ed), (x, xd), (y, yd)) = operands.map(rational)
        val n = (a * ed - e * ad) * x * bd * cd * yd + (c * bd - b * cd) * y * ad * ed * xd
        val m = ad * bd * cd * ed * xd * yd
        val expected = normalize(n, m, false)
        val (num, den) = rational(expected)
        for ((port, v) <- (d.io.coefficients.toSeq ++ d.io.values.toSeq).zip(operands)) {
          port.significand.poke(v.sig.U)
          port.exponent.poke(v.exponent.S)
          port.negative.poke(v.sign.B)
        }
        d.io.start.poke(true.B); d.clock.step(); d.io.start.poke(false.B)
        PointLineReference.zero(d.io.coefficients)
        PointLineReference.zero(d.io.values)
        var i = 0
        while (i != cancel && !d.io.result.valid.peek().litToBoolean && i < 280) {
          d.clock.step(); i += 1
        }
        assert(i < 280)
        if (cancel >= 0) {
          assert(i == cancel)
          d.io.cancel.poke(true.B)
          d.io.result.valid.expect(false.B)
        } else {
          d.io.result.valid.expect(true.B)
          d.io.result.bits.negative.expect(expected.sign.B)
          d.io.result.bits.exponent.expect(expected.exponent.S)
          d.io.result.bits.significand.expect(expected.sig.U)
          d.io.result.bits.special.expect(0.U)
          d.io.inexact.expect((num * m != n * den).B)
        }
        d.clock.step()
        d.io.cancel.poke(false.B)
        d.io.result.valid.expect(false.B)
        i
      }
      // Two 48-bit products that differ by one even though both round to
      // the same binary32 value. Check both orders and the entire exponent span.
      for (exponent <- Seq(-126, -1, 0, 80, 127)) {
        val words = Seq(0x800001, 0x800001, 0x800000, 0x800002).map(s => E(false, exponent, s))
        check(words); check(words.drop(2) ++ words.take(2)); check(words.take(2) ++ words.take(2))
      }
      val random = new Random(2047)
      val crossing =
        Seq(2.0, -Math.scalb(1.0, -98), 1.0, 1.0, Math.scalb(1.0, 100), -Math.scalb(1.0, 100)).map(z => decode(fp(z)))
      val latency = check(crossing)
      for (step <- 0 to latency) check(crossing, step)
      check(crossing.map(v => v.copy(sign = !v.sign)))
      for (i <- 0 until 128) {
        val values =
          Seq.fill(6)(E(random.nextBoolean(), random.nextInt(600) - 300, 0x800000 + random.nextInt(0x800000)))
        check(values)
        check(values.updated(3, values.head).updated(2, values(1)))
      }
      for (i <- 0 until 1024) {
        val values = Seq.fill(6) {
          val bits = BigInt(random.nextInt().toLong & 0xffffffffL)
          decode(if (((bits >> 23) & 255) == 255) BigInt(0) else bits)
        }
        check(values)
      }
      for (delta <- 0 to 52; negative <- Seq(true, false))
        check(Seq(E(false, 0, 0x800000), E(false, 0, 0x800000), E(negative, -delta, 0x800001), E(false, 0, 0x800000)))
    }
  }

  it should "preserve visible extreme and ordinary lines through real viewport and raster stages" in {
    val p = VertexShaderStageConfig(VertexInputFetchConfig(1, 1), 1)
    val g = GraphicsConfig(screenWidth = 4, screenHeight = 4)
    val huge = Math.scalb(1.0, 100)
    val maximum = java.lang.Float.MAX_VALUE.toDouble
    val horizontal = (0 until 4).map(x => (x, 1)).toSet
    val vertical = (0 until 4).map(y => (2, y)).toSet
    val diagonal = (0 until 4).map(i => (i, i)).toSet
    type Position = (Double, Double, Double, Double)
    def pos(x: Double, y: Double, w: Double = 1.0, z: Double = 0.0): Position = (x * w, y * w, z * w, w)
    simulate(new GuardRasterHarness(p, g)) { d =>
      PointLineReference.zero(d.io)
      d.reset.poke(true.B); d.clock.step(); d.reset.poke(false.B)
      def run(
          positions: Seq[Position],
          pixels: Set[(Int, Int)],
          clipped: Boolean,
          mode: Int = 0,
          origin: Int = 0,
          extent: Int = 4,
          cancelAt: Int = -1,
          ramp: Boolean = false,
          depth: Double = 0.5,
          pointSize: Double = 1.0,
          viewportFault: Boolean = false
      ): Unit = {
        val q = d.io.in.bits
        PointLineReference.zero(q)
        q.kind.poke((positions.size - 1).U)
        q.topology.poke((positions.size - 1).U)
        q.vertexCount.poke(positions.size.U)
        q.provokingVertex.poke((positions.size - 1).U)
        q.varyingSlots.poke(1.U)
        q.flatMask.poke(4.U)
        d.io.linear.poke(2.U)
        for (((x, y, z, w), i) <- positions.zipWithIndex) {
          val v = q.vertices(i)
          v.ordinal.poke((i + 1).U)
          v.vertexId.poke((i + 1).U)
          for ((value, j) <- Seq(x, y, z, w).zipWithIndex) v.position(j).poke(fp(value).U)
          val smooth = if (ramp) x else 0.25
          val linear = if (ramp) x / w else 0.5
          for ((value, j) <- Seq(smooth, linear, 7.0 + i, 0.75).zipWithIndex) v.varyings(0)(j).poke(fp(value).U)
        }
        val view = d.io.viewport
        view.version.poke(1.U); view.x.poke(origin.S); view.y.poke(0.S)
        view.extentX.poke(extent.U); view.extentY.poke(4.U)
        view.nearDepth.poke(0.U); view.farDepth.poke(fp(1).U)
        val settings = TriangleRasterReference.Settings(width = 4, height = 4, mode = mode)
        TriangleRasterReference.state(d.io.settings, settings)
        var expected = Map.empty[(Int, Int), FragmentInterpolationReference.Lane]
        d.io.settings.pointSize.poke(fp(pointSize).U)
        d.io.in.valid.poke(true.B); d.io.in.ready.expect(true.B)
        d.clock.step(); d.io.in.valid.poke(false.B)
        PointLineReference.zero(q)
        view.extentX.poke(0.U); d.io.linear.poke(0.U)
        var cycles = 0
        var seen = Set.empty[(Int, Int)]
        var clipDone = false; var viewDone = false; var rasterDone = false
        var held: Option[BigInt] = None
        while (d.io.busy.peek().litToBoolean && cycles < 100000) {
          d.io.cancel.poke((cycles == cancelAt).B)
          d.io.out.ready.poke((cycles % 5 < 2).B)
          if (d.io.clipDone.valid.peek().litToBoolean) {
            assert(!clipDone)
            clipDone = true
            val r = d.io.clipDone.bits
            r.status.expect((if (cancelAt >= 0) 4 else 0).U)
            if (cancelAt < 0) {
              r.zeroW.expect(viewportFault.B)
              r.culled.expect((pixels.isEmpty && !viewportFault).B)
              r.outputs.expect((if (pixels.isEmpty && !viewportFault) 0 else 1).U)
              assert((r.planes.peek().litValue != 0) == clipped)
            }
          }
          if (d.io.window.valid.peek().litToBoolean) {
            val w = d.io.window.bits
            w.guardBandRequired.expect(false.B)
            w.clipped.clipped.expect(clipped.B)
            for (i <- positions.indices) {
              val v = w.vertices(i)
              val a = w.clipped.primitive.vertices(i).varyings(0)
              a(3).expect(fp(0.75).U)
              if (!ramp) { a(0).expect(fp(0.25).U); a(1).expect(fp(0.5).U) }
              v.fixedValid.expect(true.B)
              for (coord <- Seq(v.screenX, v.screenY)) assert(coord.peek().litValue.abs < (BigInt(1) << 30))
            }
            // Independently round each edge, product, sum and quotient.
            // Even a constant 0.75 need not divide back to itself exactly.
            val vertices = w.vertices.take(positions.size).toVector
            val coords = vertices.map(v => (v.screenX.peek().litValue, v.screenY.peek().litValue))
            val invW = vertices.map { v =>
              val r = v.reciprocalW
              E(r.negative.peek().litToBoolean, r.exponent.peek().litValue.toInt, r.significand.peek().litValue)
            }
            val attributes = w.clipped.primitive.vertices
              .take(positions.size)
              .toVector
              .map(v => v.varyings(0).map(_.peek().litValue).toVector)
            val data = FragmentInterpolationReference.Data(
              invW,
              vertices.map(_.windowDepth.peek().litValue),
              attributes,
              4,
              1,
              2
            )
            val quads = PointLineReference.raster(
              TriangleRasterReference.Triangle(coords, data),
              positions.size - 1,
              settings,
              g,
              PointLineReference.Sizes(point = pointSize)
            )
            expected = (for (q <- quads; (s, l) <- q.samples.zip(q.lanes) if s.mask != 0) yield (s.x, s.y) -> l).toMap
            assert(expected.keySet == pixels, s"$positions $coords ${expected.keySet} vs $pixels")
          }
          if (d.io.viewDone.valid.peek().litToBoolean) {
            assert(!viewDone)
            viewDone = true
            d.io.viewDone.bits.status.expect((if (viewportFault) 7 else 0).U)
          }
          if (d.io.out.valid.peek().litToBoolean) {
            val raw = d.io.out.bits.peek().litValue
            held.foreach(word => assert(word == raw))
            held = if (d.io.out.ready.peek().litToBoolean) None else Some(raw)
            if (held.isEmpty) {
              for (lane <- d.io.out.bits.values.lanes if lane.covered.peek().litToBoolean) {
                val pixel = (lane.x.peek().litValue.toInt, lane.y.peek().litValue.toInt)
                assert(!seen(pixel), s"duplicate pixel $pixel")
                seen += pixel
                lane.coverageMask.expect(((1 << (1 << mode)) - 1).U)
                lane.windowDepth.expect(fp(depth).U)
                val ndc = (pixel._1 + 0.5 - origin) * 2 / extent - 1
                if (ramp && positions.head._4 != positions.last._4) {
                  // Symmetric ±2^100 projected endpoints. Over this frame
                  // reciprocal W rounds to the mean of the two reciprocals.
                  val invW = (1 / positions.head._4 + 1 / positions.last._4) / 2
                  lane.fragCoordW.expect(fp(invW).U)
                  val smooth = number(lane.varyings(0)(0).peek().litValue)
                  assert(math.abs(smooth * invW - ndc) < 1.0 / 255, s"$pixel $smooth * $invW vs $ndc")
                } else lane.varyings(0)(0).expect(fp(if (ramp) ndc else 0.25).U)
                lane.varyings(0)(1).expect(fp(if (ramp) ndc else 0.5).U)
                lane.varyings(0)(2).expect(fp(6.0 + positions.size).U)
                val reference = expected(pixel)
                lane.fragCoordW.expect(pack(reference.reciprocal).U)
                for ((v, word) <- lane.varyings(0).zip(reference.values)) v.expect(word.U)
              }
            }
          }
          if (d.io.rasterDone.valid.peek().litToBoolean) {
            assert(!rasterDone)
            rasterDone = true
            d.io.rasterDone.bits.status.expect(0.U)
            d.io.rasterDone.bits.coveredSamples.expect((pixels.size << mode).U)
          }
          d.clock.step(); cycles += 1
        }
        d.io.cancel.poke(false.B)
        assert(
          cycles < 100000 && clipDone && viewDone == (pixels.nonEmpty || viewportFault) && rasterDone == pixels.nonEmpty
        )
        assert(seen == pixels, s"$positions $seen instead of $pixels")
      }
      val long = Seq(pos(-huge, -0.25), pos(huge, -0.25))
      val ascending = Seq(pos(-huge, -huge), pos(huge, huge))
      for (mode <- 0 to 2) {
        run(long, horizontal, true, mode)
        run(long.reverse, horizontal, true, mode)
        run(Seq(pos(0.25, -huge), pos(0.25, huge)), vertical, true, mode)
      }
      run(long, horizontal, true, ramp = true)
      run(ascending, diagonal, true, ramp = true)
      run(ascending.reverse, diagonal, true)
      run(Seq(pos(-huge, huge), pos(huge, -huge)), (0 until 4).map(x => (x, 3 - x)).toSet, true)
      // The 48-bit products differ by one low bit. A rounded product
      // would move these samples onto the main diagonal.
      val m = (1 << 23).toDouble
      val offset = Seq(pos(-(m + 1) * m, -(m + 2) * m), pos(m * m, (m + 1) * m))
      val above = (0 until 3).map(x => (x, x + 1)).toSet
      run(offset, above, true)
      run(offset.reverse, above, true)
      for (z <- Seq(-2.0, 2.0))
        run(
          Seq(pos(-huge, -0.25, z = z), pos(huge, -0.25)),
          // Projected start (2, 1.5) lies on the right diamond tip of
          // column 1. The negative perturbation starts inside it.
          horizontal.filter(_._1 >= 1),
          true,
          depth = if (z > 0) 1 else 0
        )
      // z = -2 and 2^-98 reach z = -1 at t = 1 / (2 + 2^-98).
      // For X = ±2^100 this is X ≈ -2, before column 0. Rounding t
      // to 1/2 first would drop that column. Reverse the far-plane case.
      val delta = Math.scalb(1.0, -98)
      run(Seq(pos(-huge, -0.25, z = -2), pos(huge, -0.25, z = delta)), horizontal, true, depth = 0)
      run(Seq(pos(huge, -0.25, z = -delta), pos(-huge, -0.25, z = 2)), horizontal, true, depth = 1)
      run(
        Seq(pos(-huge, 0.75, z = -2), pos(huge, 0.75, z = delta)),
        horizontal.map(p => (p._1, 3)),
        true,
        depth = 0,
        ramp = true
      )
      run(
        Seq(pos(-huge, -0.75, z = -delta), pos(huge, -0.75, z = 2)),
        horizontal.map(p => (p._1, 0)),
        true,
        depth = 1,
        ramp = true
      )
      run(Seq(pos(-maximum, -maximum), pos(maximum, maximum)), diagonal, true)
      val unequal = Seq(pos(-huge, -0.25, 2.0), pos(huge, -0.25, 0.5))
      run(unequal, horizontal, true, ramp = true)
      run(unequal.reverse, horizontal, true, ramp = true)
      run(Seq(pos(-1.25, 0.75)), Set((0, 2), (0, 3)), false, pointSize = 3)
      run(Seq(pos(-huge, -0.25), pos(huge, -0.25)), horizontal, true, origin = -32768, extent = 1)
      val undefined = (huge, 0.0, 0.0, 0.0)
      run(Seq(undefined), Set.empty, false, viewportFault = true)
      run(Seq(undefined, pos(0, 0)), Set.empty, false, viewportFault = true)
      run(Seq(pos(huge, 0)), Set.empty, true)
      run(Seq(pos(huge, -huge), pos(huge, huge)), Set.empty, true)
      run(Seq(pos(-4, -0.25), pos(4, -0.25)), horizontal, false)
      run(Seq(pos(0.25, -0.25)), Set((2, 1)), false)
      for (n <- Seq(4, 45, 140, 200)) {
        run(ascending, Set.empty, true, cancelAt = n)
        run(long, horizontal, true)
      }
    }
  }
}
