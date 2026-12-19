package opengpu.graphics

import chisel3._
import chisel3.util._
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec

private class PolygonDepthUnitRasterHarness(p: VertexShaderStageConfig, g: GraphicsConfig) extends Module {
  val io = IO(new Bundle {
    val in = Flipped(Decoupled(new Bundle { val draw = new Fp32TriangleRasterRequest(p); val format = UInt(3.W) }))
    val out = Decoupled(new Bundle {
      val raw = new Fp32RasterizedQuad(p, g)
      val centers = Vec(4, UInt(32.W)); val samples = Vec(4, Vec(g.maxSampleCount, UInt(32.W)))
    })
    val completion = Decoupled(new Fp32TriangleRasterCompletion)
  })
  val raster = Module(new Fp32PrimitiveRasterStage(p, g)); raster.io.cancel := false.B
  raster.io.in.valid := io.in.valid; io.in.ready := raster.io.in.ready; raster.io.in.bits := io.in.bits.draw
  val resolution =
    PolygonDepthResolution.evaluate(io.in.bits.format, io.in.bits.draw.primitive.vertices.map(_.windowDepth))
  raster.io.in.bits.depthRoundTowardZero := TypedDepthFormat.floating(io.in.bits.format)
  raster.io.in.bits.depthOffset.enabled := io.in.bits.draw.state.polygonOffsetEnable && resolution.available
  raster.io.in.bits.depthOffset.factor := io.in.bits.draw.state.polygonOffsetFactor
  raster.io.in.bits.depthOffset.units := io.in.bits.draw.state.polygonOffsetUnits
  raster.io.in.bits.depthOffset.resolution := resolution.value
  val format = Reg(UInt(3.W)); when(io.in.fire) { assert(resolution.valid); format := io.in.bits.format }
  io.out.valid := raster.io.out.valid; raster.io.out.ready := io.out.ready; io.out.bits.raw := raster.io.out.bits
  for (i <- 0 until 4) {
    io.out.bits.centers(i) := TypedDepthFormat.encode(raster.io.out.bits.values.lanes(i).windowDepth, format)
    for (s <- 0 until g.maxSampleCount)
      io.out.bits.samples(i)(s) := TypedDepthFormat.encode(raster.io.out.bits.values.lanes(i).sampleDepth(s), format)
  }
  io.completion <> raster.io.completion
}

class PolygonDepthUnitRasterSpec extends AnyFlatSpec {
  private val p = VertexShaderStageConfig(VertexInputFetchConfig(1, 1), 2)
  private val g = GraphicsConfig(screenWidth = 416, screenHeight = 320)
  private case class Result(
      center: BigInt,
      samples: Vector[BigInt],
      raw: BigInt,
      rawSamples: Vector[BigInt],
      mask: Int,
      operations: BigInt
  )
  private class Driver(d: PolygonDepthUnitRasterHarness, g: GraphicsConfig) {
    PointLineReference.zero(d.io); d.reset.poke(true.B); d.clock.step(); d.reset.poke(false.B)
    var draws = 0
    def until(condition: => Boolean): Unit = {
      var n = 0; while (!condition && n < 100000) { d.clock.step(); n += 1 }; assert(condition)
    }
    def run(
        coords: Vector[(BigInt, BigInt)],
        depth: Vector[BigInt],
        x: Int,
        y: Int,
        format: Int,
        mode: Int,
        units: Int
    ): Result = {
      val triangle = TriangleRasterReference.base.copy(
        coords = coords,
        values = FragmentInterpolationReference.Data(
          Vector.fill(3)(Fp32ViewportReference.decode(Fp32ViewportReference.fp(1))),
          depth,
          Vector.fill(3)(Vector.fill(8)(BigInt(0))),
          0,
          0
        )
      )
      val settings = TriangleRasterReference.Settings(
        width = g.screenWidth,
        height = g.screenHeight,
        mode = mode,
        scissor = true,
        minX = x,
        minY = y,
        maxX = x + 1,
        maxY = y + 1
      )
      val quads = TriangleRasterReference.raster(triangle, settings, g); assert(quads.size == 1)
      val laneIndex = quads.head.samples.indexWhere(_.mask != 0); assert(laneIndex >= 0)
      PointLineReference.zero(d.io.in.bits); TriangleRasterReference.primitive(d.io.in.bits.draw.primitive, triangle)
      TriangleRasterReference.state(d.io.in.bits.draw.state, settings)
      val state = d.io.in.bits.draw.state; state.version.poke(2.U); state.polygonOffsetEnable.poke((units != 0).B)
      state.polygonOffsetFactor.poke(0.U); state.polygonOffsetUnits.poke(Fp32ViewportReference.fp(units).U)
      d.io.in.bits.format.poke(format.U); d.io.in.valid.poke(true.B); until(d.io.in.ready.peek().litToBoolean)
      d.clock.step(); d.io.in.valid.poke(false.B); d.io.in.bits.format.poke(7.U);
      state.polygonOffsetUnits.poke("h7fc00000".U)
      until(d.io.out.valid.peek().litToBoolean)
      val q = d.io.out.bits; val lane = q.raw.values.lanes(laneIndex)
      lane.x.expect(x.S); lane.y.expect(y.S); lane.covered.expect(true.B)
      val mask = lane.coverageMask.peek().litValue.toInt; assert(mask != 0)
      val result = Result(
        q.centers(laneIndex).peek().litValue,
        q.samples(laneIndex).map(_.peek().litValue).toVector,
        lane.windowDepth.peek().litValue,
        lane.sampleDepth.map(_.peek().litValue).toVector,
        mask,
        0
      )
      val held = q.peek().litValue; for (_ <- 0 until 3) { d.clock.step(); assert(q.peek().litValue == held) }
      d.io.out.ready.poke(true.B); d.clock.step(); d.io.out.ready.poke(false.B)
      until(d.io.completion.valid.peek().litToBoolean); d.io.completion.bits.status.expect(0.U)
      d.io.completion.bits.outputQuads.expect(1.U);
      d.io.completion.bits.coveredSamples.expect(Integer.bitCount(mask).U)
      val operations = d.io.completion.bits.arithmeticOperations.peek().litValue
      d.io.completion.ready.poke(true.B); d.clock.step(); d.io.completion.ready.poke(false.B); draws += 1
      result.copy(operations = operations)
    }

    def codes(t: TriangleRasterReference.Triangle, format: Int, mode: Int, sign: Int): Vector[BigInt] = {
      val result = run(t.coords, t.values.depth, 0, 0, format, mode, sign)
      val count = 1 << mode
      assert(result.mask == (1 << count) - 1)
      result.center +: result.samples.take(count)
    }
  }

  it should "distinguish D24 planes separated by exactly one resolution step near the half-depth tie" in {
    val coordinates = Vector((-90880, -58597), (90880, -58597), (-60947, 39297)).map { case (x, y) =>
      (BigInt(x + 128), BigInt(y + 128))
    }
    val low = Vector("3e000005", "3effffff", "3effffff").map(BigInt(_, 16))
    val high = Vector("3e00000b", "3f000001", "3f000001").map(BigInt(_, 16))
    import Fp32ViewportReference.{number => value}
    assert(low.zip(high).forall { case (a, b) => value(b) - value(a) == value(BigInt("33c00000", 16)) })
    import TriangleRasterReference.base
    def plane(words: Vector[BigInt]) =
      base.copy(coords = coordinates, values = base.values.copy(depth = words))
    // The pixel center lies one signed edge unit inside the triangle.
    val weights = Vector.tabulate(3)(i => TriangleRasterReference.edgeAt(plane(low), i, 128, 128))
    assert(weights.min == 1 && weights.sum == BigInt("17793213440"))
    val small = GraphicsConfig(screenWidth = 8, screenHeight = 8)
    simulate(new PolygonDepthUnitRasterHarness(p, small)) { d =>
      val driver = new Driver(d, small)
      for (format <- Seq(TypedDepthFormat.d24, TypedDepthFormat.d24s8)) {
        val before = driver.codes(plane(low), format, mode = 0, sign = 0)
        val after = driver.codes(plane(high), format, mode = 0, sign = 0)
        assert(
          before == Vector.fill(2)(BigInt(0x7fffff)) && after == Vector.fill(2)(BigInt(0x800000)),
          s"interior D24 pair $before $after"
        )
      }
    }
  }

  it should "keep exact depth translations distinct across fixed and floating encoders with offset disabled" in {
    import Fp32ViewportReference.{fp, number}
    import TriangleRasterReference.base
    import TypedDepthFormat._
    // The highest vertices cross an exponent boundary. Every endpoint of
    // both planes must still be exactly representable in binary32.
    val fixed16 = Vector(0, 0x37000000, 0x37ffffff)
    val fixed24 = Vector(0x3e000005, 0x3e800000, 0x3effffff)
    val floating = Seq(
      Vector(0x3e800000, 0x3ec00000, 0x3effffff),
      Vector(1, 3, 0x007fffff)
    )
    val small = GraphicsConfig(screenWidth = 8, screenHeight = 8)
    simulate(new PolygonDepthUnitRasterHarness(p, small)) { d =>
      val driver = new Driver(d, small)
      val cases = Seq(
        (d16, fixed16, number(BigInt(0x37804001))),
        (d24, fixed24, number(BigInt(0x33c00000))),
        (d24s8, fixed24, number(BigInt(0x33c00000)))
      ) ++ (for (format <- Seq(d32f, d32fs8); words <- floating)
        yield (format, words, java.lang.Math.ulp(number(BigInt(words.max)).toFloat).toDouble))
      for ((format, words, step) <- cases) {
        val lower = words.map(BigInt(_))
        val upper = lower.map(z => fp(number(z) + step))
        assert(lower.zip(upper).forall { case (a, b) => number(b) - number(a) == step })
        for (mode <- 0 to 2; reverse <- Seq(false, true)) {
          def draw(depths: Vector[BigInt]): Vector[BigInt] = {
            val t = base.copy(
              coords = if (reverse) base.coords.reverse else base.coords,
              values = base.values.copy(depth = if (reverse) depths.reverse else depths)
            )
            driver.codes(t, format, mode, sign = 0)
          }
          val before = draw(lower)
          val after = draw(upper)
          assert(
            before.zip(after).forall { case (a, b) => b > a },
            s"translation collapsed format=$format mode=$mode reverse=$reverse words=$words $before $after"
          )
        }
      }
      assert(driver.draws == 84)
    }
  }

  it should "change the encoded center and each covered sample by a signed resolution step" in {
    import Fp32ViewportReference.fp
    import TriangleRasterReference.base
    import TypedDepthFormat._
    val small = GraphicsConfig(screenWidth = 8, screenHeight = 8)
    simulate(new PolygonDepthUnitRasterHarness(p, small)) { d =>
      val driver = new Driver(d, small)
      val sloped = Vector(0.25f, 0.75f, 0.375f)
      val planes = Seq(Vector.fill(3)(0.5f), sloped)
      val floatingPlanes =
        Seq(Vector.fill(3)(java.lang.Math.nextDown(0.5f)), Vector.fill(3)(java.lang.Float.intBitsToFloat(7)))
      for (format <- Seq(d16, d24, d24s8, d32f, d32fs8); mode <- 0 to 2; reverse <- Seq(false, true)) {
        val floating = format == d32f || format == d32fs8
        val maximum = if (format == d16) 65535 else 16777215
        val samples = 1 << mode
        for (depths <- planes ++ (if (floating) floatingPlanes else Seq.empty)) {
          val step =
            if (floating) java.lang.Math.ulp(depths.max)
            else java.lang.Float.intBitsToFloat(if (format == d16) 0x37804001 else 0x33c00000)
          val triangle = base.copy(
            coords = if (reverse) base.coords.reverse else base.coords,
            values = base.values.copy(depth = (if (reverse) depths.reverse else depths).map(z => fp(z)))
          )
          // Exact dyadic plane over an 8x8 right triangle. Sample locations
          // are quarter offsets, independent of the hardware edge arithmetic.
          val positions = Vector((0.5, 0.5)) ++ Vector.tabulate(samples) { i =>
            val row = if (mode == 1) i else i / 2
            if (mode == 0) (0.5, 0.5) else (0.25 + (i % 2) * 0.5, 0.25 + row * 0.5)
          }
          def run(sign: Int): Vector[BigInt] = {
            val codes = driver.codes(triangle, format, mode, sign)
            val expected = positions.map { case (x, y) =>
              val depth = if (depths == sloped) 0.25 + x / 16 + y / 64 else depths.head.toDouble
              val biased = (depth + sign * step.toDouble).toFloat
              if (floating) fp(biased) else BigInt(math.rint(biased.toDouble * maximum).toLong)
            }
            assert(codes == expected, s"format=$format mode=$mode reverse=$reverse sign=$sign depths=$depths")
            codes
          }
          val baseline = run(0)
          for (sign <- Seq(-1, 1)) {
            val shifted = run(sign)
            assert(shifted.zip(baseline).forall { case (z, before) => (z - before) * sign > 0 })
          }
        }
      }
    }
  }

  it should "resolve signed unit offsets through actual raster setup sample depth and every depth encoder" in {
    val coordinates = Vector((0, 0), (104394, 46434), (31737, 80300)).map { case (x, y) => (BigInt(x), BigInt(y)) }
    val boundary = Vector((-90880, -58597), (90880, -58597), (-60947, 39297)).map { case (x, y) =>
      (BigInt(x + 128), BigInt(y + 128))
    }
    val cases = Vector(
      ("sloped", coordinates, Vector("3ee9df5d", "3e79575c", "3e7f3778").map(BigInt(_, 16)), 225, 186),
      ("subnormal", coordinates, Vector(1000001, 200002, 300003).map(BigInt(_)), 225, 186),
      ("boundary", boundary, Vector("3e000001", "3efffffe", "3efffffe").map(BigInt(_, 16)), 0, 0)
    )
    simulate(new PolygonDepthUnitRasterHarness(p, g)) { d =>
      val driver = new Driver(d, g)
      import driver.draws
      var distinctCenters = 0; var distinctSamples = 0; var clampedEndpoints = 0
      for ((name, coords, depth, x, y) <- cases; reverse <- Seq(false, true); format <- 1 to 5; mode <- 0 to 2) {
        val positions = if (reverse) coords.reverse else coords; val zs = if (reverse) depth.reverse else depth
        val baseline = driver.run(positions, zs, x, y, format, mode, 0)
        val r =
          if (format == 1) BigInt("37804001", 16)
          else if (format == 2 || format == 4) BigInt("33c00000", 16)
          else
            BigInt(
              java.lang.Float
                .floatToRawIntBits(java.lang.Math.ulp(java.lang.Float.intBitsToFloat(depth.max.toInt)))
                .toLong & 0xffffffffL
            )
        def check(before: BigInt, after: BigInt, raw: BigInt, sign: Int): Boolean = {
          val z = Fp32ViewportReference.number(raw); val unit = Fp32ViewportReference.number(r)
          if ((sign < 0 && z < unit) || (sign > 0 && z + unit > 1)) {
            val endpoint = if (sign < 0) BigInt(0) else TypedDepthReference.encode(Fp32ViewportReference.fp(1), format)
            assert(
              after == endpoint,
              s"offset outside the depth range must clamp to its encoded endpoint: $name format=$format sign=$sign"
            )
            clampedEndpoints += 1; false
          } else {
            assert(
              if (sign < 0) after < before else after > before,
              s"offset unit collapsed case=$name format=$format mode=$mode reverse=$reverse sign=$sign before=${before.toString(16)} after=${after.toString(16)}"
            );
            true
          }
        }
        for (sign <- Seq(-1, 1)) {
          val biased = driver.run(positions, zs, x, y, format, mode, sign); assert(biased.mask == baseline.mask)
          assert(
            biased.operations - baseline.operations == 13 + 4 + (if (mode == 0) 0 else Integer.bitCount(baseline.mask))
          )
          if (check(baseline.center, biased.center, baseline.raw, sign)) distinctCenters += 1
          for (s <- 0 until (1 << mode) if (baseline.mask & (1 << s)) != 0)
            if (check(baseline.samples(s), biased.samples(s), baseline.rawSamples(s), sign)) distinctSamples += 1
        }
      }
      assert(draws == 270 && distinctCenters > 100 && distinctSamples > 100)
      info(
        s"POLYGON_DEPTH_UNITS draws=$draws distinctCenters=$distinctCenters distinctSamples=$distinctSamples clampedEndpoints=$clampedEndpoints formats=5 modes=3 windings=2 geometries=3 signedUnits=true factorZero=true actualSetupAndInterpolation=true actualDepthEncode=true immutableFormat=true heldQuads=true healthyReuse=true"
      )
    }
  }
}
