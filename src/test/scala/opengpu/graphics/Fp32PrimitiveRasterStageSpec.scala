package opengpu.graphics

import chisel3._
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec
import scala.util.Random

class Fp32PrimitiveRasterStageSpec extends AnyFlatSpec {
  import TriangleRasterReference.{Triangle, Quad, Settings, base, primitive, state, check}
  import PointLineReference._
  import Fp32ViewportReference.fp
  private val p = VertexShaderStageConfig(VertexInputFetchConfig(1, 1), 2);
  private val g = GraphicsConfig(screenWidth = 8, screenHeight = 8)
  private class Driver(val d: Fp32PrimitiveRasterStage) {
    zero(d.io); d.reset.poke(true.B); d.clock.step(); d.reset.poke(false.B); var cycle = 0; var accepted = 0;
    var kind = 0
    var expected = Vector.empty[Quad]; var settings = Settings(); var sizes = Sizes(); var source = base;
    var exactLocal: Option[(Fp32ViewportReference.E, Fp32ViewportReference.E)] = None; var origin = (0, 0);
    var hold = false; var held: Option[BigInt] = None
    def tick(): Unit = {
      d.io.out.ready.poke((!hold && cycle % 7 < 5).B)
      if (d.io.out.valid.peek().litToBoolean) {
        val bits = d.io.out.bits.peek().litValue; held.foreach(v => assert(v == bits))
        if (d.io.out.ready.peek().litToBoolean) {
          assert(accepted < expected.size); val e = expected(accepted)
          assert(
            d.io.out.bits.values
              .lanes(0)
              .x
              .peek()
              .litValue == e.samples.head.x && d.io.out.bits.values.lanes(0).y.peek().litValue == e.samples.head.y,
            s"quad mismatch kind=$kind sampleMode=${settings.mode} sizes=$sizes coords=${source.coords} index=$accepted actual=${d.io.out.bits.values.lanes
                .map(v => (v.x.peek().litValue, v.y.peek().litValue, v.coverageMask.peek().litValue))} expected=${e.samples}"
          )
          check(d.io.out.bits, e, settings)
          SampleDepthReference.check(
            d.io.out.bits.values,
            SampleDepthReference.depths(source, kind, e.samples, settings.mode, g)
          )
          d.io.out.bits.values.primitiveKind.expect(kind.U)
          for (i <- 0 until 4; c <- 0 until 2) {
            val want =
              if (kind == 0)
                exactLocal
                  .map(v => exactPointCoord(v, origin, e.samples(i).x, e.samples(i).y, sizes)(c))
                  .getOrElse(pointCoord(source.coords.head, e.samples(i).x, e.samples(i).y, sizes, g)(c))
              else BigInt(0)
            d.io.out.bits.values.lanes(i).pointCoord(c).expect(want.U)
          }
          accepted += 1; held = None
        } else held = Some(bits)
      } else assert(held.isEmpty)
      d.clock.step(); cycle += 1
    }
    def until(q: => Boolean): Unit = {
      var n = 0; while (!q && n < 200000) { tick(); n += 1 };
      assert(q, s"primitive owner stalled cycle=$cycle accepted=$accepted")
    }
    def prepare(
        k: Int,
        t: Triangle = base,
        s: Settings = Settings(),
        z: Sizes = Sizes(),
        model: Boolean = true
    ): Unit = {
      exactLocal = None; origin = (0, 0); kind = k; settings = s; sizes = z; source = t; accepted = 0
      expected =
        if (!model) Vector.empty else if (k == 2) TriangleRasterReference.raster(t, s, g) else raster(t, k, s, g, z)
      zero(d.io.in.bits); primitive(d.io.in.bits.primitive, t); state(d.io.in.bits.state, s)
      d.io.in.bits.linearMask.poke(t.values.linear.U)
      d.io.in.bits.state.pointSize.poke(fp(z.point).U); d.io.in.bits.state.lineWidth.poke(fp(z.line).U)
      val a = d.io.in.bits.primitive.clipped.primitive; a.kind.poke(k.U);
      a.topology.poke((if (k == 0) 0 else if (k == 1) 1 else 4).U)
      a.vertexCount.poke((k + 1).U); a.provokingVertex.poke(k.U)
      for (i <- 0 to k) {
        val v = d.io.in.bits.primitive.vertices(i)
        for ((target, n) <- Seq(v.localX -> t.coords(i)._1, v.localY -> t.coords(i)._2)) {
          val e = Fp32ViewportReference.scale(FragmentInterpolationReference.edge(n), -g.subPixelBits)
          target.negative.poke(e.sign.B); target.exponent.poke(e.exponent.S); target.significand.poke(e.sig.U);
          target.special.poke(0.U)
        }
      }
    }
    def submit(): Unit = {
      d.io.in.valid.poke(true.B); until(d.io.in.ready.peek().litToBoolean); tick(); d.io.in.valid.poke(false.B)
    }
    def finish(status: Int = 0): Unit = {
      until(d.io.completion.valid.peek().litToBoolean); val r = d.io.completion.bits; r.status.expect(status.U);
      r.outputQuads.expect(accepted.U)
      if (status == 0) {
        assert(
          accepted == expected.size,
          s"primitive outputs=$accepted expected=${expected.size} kind=$kind mode=${settings.mode} coords=${source.coords} launched=${r.launched.peek().litValue} empty=${r.emptyBounds.peek().litValue}"
        )
        val pixels = expected.flatMap(_.samples); r.coveredLanes.expect(pixels.count(_.mask != 0).U);
        r.coveredSamples.expect(pixels.map(x => Integer.bitCount(x.mask)).sum.U)
      }
      val held = r.peek().litValue;
      for (_ <- 0 until 6) { tick(); d.io.busy.expect(true.B); assert(r.peek().litValue == held) }
      d.io.completion.ready.poke(true.B); tick(); d.io.completion.ready.poke(false.B); d.io.busy.expect(false.B)
    }
    def run(k: Int, t: Triangle = base, s: Settings = Settings(), z: Sizes = Sizes()): Unit = {
      prepare(k, t, s, z); submit(); finish()
    }
  }
  it should "apply the raster sample mask before pixel and per-sample interpolation" in {
    simulate(
      new Fp32PrimitiveRasterStage(p, g, sampleShading = true, retainInterpolation = true, rasterSampleMask = true)
    ) { d =>
      val driver = new Driver(d)
      val cases = Seq((0, 0), (0, 16), (1, 17), (1, 18), (2, 26), (2, 21), (2, 16))
      for ((mode, word) <- cases; perSample <- Seq(false, true)) {
        val settings = Settings(mode = mode)
        val allowed = if (word == 0) 15 else word & 15
        driver.prepare(2, base, settings)
        val raw = TriangleRasterReference.raster(base, settings, g)
        val coverage = raw.map(q => q.samples.map(_.mask & allowed))
        val expected = raw.zip(coverage).flatMap { case (quad, original) =>
          if (!original.exists(_ != 0)) Vector.empty
          else if (perSample)
            (0 until (1 << mode))
              .map { sample =>
                val plane = original.map(_ & (1 << sample))
                (quad, original, plane, sample)
              }
              .filter(_._3.exists(_ != 0))
              .toVector
          else Vector((quad, original, original, 0))
        }
        d.io.rasterMask.get.poke(word.U); d.io.perSample.get.poke(perSample.B)
        driver.submit()
        d.io.rasterMask.get.poke(16.U); d.io.perSample.get.poke((!perSample).B)
        var cycle = 0; var seen = 0
        while (!d.io.completion.valid.peek().litToBoolean && cycle < 200000) {
          val ready = cycle % 5 < 3
          d.io.out.ready.poke(ready.B)
          if (ready && d.io.out.valid.peek().litToBoolean) {
            assert(seen < expected.size)
            val (quad, original, plane, sample) = expected(seen)
            val out = d.io.out.bits
            out.values.perSample.expect(perSample.B); out.values.sampleId.expect(sample.U)
            for (lane <- 0 until 4) {
              val value = out.values.lanes(lane)
              value.x.expect(quad.samples(lane).x.S); value.y.expect(quad.samples(lane).y.S)
              value.coverageMask.expect(plane(lane).U); value.covered.expect((plane(lane) != 0).B)
              out.interpolation.get.quad.lanes(lane).coverageMask.expect(original(lane).U)
            }
            seen += 1
          }
          d.clock.step(); cycle += 1
        }
        d.io.completion.valid.expect(true.B); d.io.completion.bits.status.expect(0.U)
        assert(seen == expected.size)
        d.io.completion.bits.discardedQuads.expect(coverage.count(_.forall(_ == 0)).U)
        d.io.completion.bits.coveredSamples.expect(expected.flatMap(_._3).map(Integer.bitCount).sum.U)
        d.io.completion.ready.poke(true.B); d.clock.step(); d.io.completion.ready.poke(false.B)
      }
    }
  }

  it should "partition four-sample coverage across the internal edge of a clipped fan" in {
    val settings = Settings(width = 4, height = 4, mode = 2)
    def part(points: (Int, Int)*): Triangle =
      base.copy(coords = points.map { case (x, y) =>
        (BigInt(x) << g.subPixelBits, BigInt(y) << g.subPixelBits)
      }.toVector)
    val parts = Vector(part((0, 4), (0, 0), (4, 0)), part((0, 4), (4, 0), (4, 4)))
    val masks = parts.map { triangle =>
      TriangleRasterReference
        .raster(triangle, settings, g)
        .flatMap(_.samples)
        .map(sample => (sample.x, sample.y) -> sample.mask)
        .toMap
    }
    for (x <- 0 until 4; y <- 0 until 4) {
      val first = masks.head.getOrElse((x, y), 0)
      val second = masks.last.getOrElse((x, y), 0)
      assert((first & second) == 0)
      assert((first | second) == 15)
      if (x + y == 3) assert(Set(first & 11, second & 11) == Set(3, 8))
    }
    simulate(
      new Fp32PrimitiveRasterStage(
        p.copy(clipPolygonCoverage = true),
        g,
        sampleShading = true,
        retainInterpolation = true,
        rasterSampleMask = true
      )
    ) { dut =>
      var selected = 0
      var referenceMasks = masks
      val driver = new Driver(dut) {
        override def tick(): Unit = {
          if (dut.io.out.valid.peek().litToBoolean) {
            val context = dut.io.out.bits.interpolation.get
            val coverage = dut.io.out.bits.polygonCoverage.get
            coverage.valid.expect((selected != 0).B)
            if (selected != 0) for ((lane, mask) <- context.quad.lanes.zip(coverage.bits)) {
              val point = (lane.x.peek().litValue.toInt, lane.y.peek().litValue.toInt)
              val union = referenceMasks.indices
                .filter(i => (selected & (1 << i)) != 0)
                .map(i => referenceMasks(i).getOrElse(point, 0))
                .foldLeft(0)(_ | _)
              mask.expect(union.U)
            }
          }
          super.tick()
        }
      }
      def launch(index: Int, enabled: Int): Unit = {
        selected = enabled
        driver.prepare(2, parts(index), settings)
        val polygon = dut.io.in.bits.primitive.clipPolygon.get
        polygon.count.poke(4.U)
        polygon.parts.poke(enabled.U)
        val points = parts.head.coords :+ parts.last.coords.last
        for ((point, (x, y)) <- polygon.points.zip(points)) {
          point.x.poke(x.S)
          point.y.poke(y.S)
        }
        dut.io.in.bits.primitive.clipped.clipped.poke(true.B)
        dut.io.in.bits.primitive.clipped.partIndex.poke(index.U)
        dut.io.in.bits.primitive.clipped.partCount.poke(parts.size.U)
        driver.submit()
        polygon.parts.poke(0.U)
      }
      for (index <- parts.indices) {
        launch(index, 3)
        driver.finish()
      }
      // Cancel with a published quad blocked and more work in flight. The mask
      // must stay paired with that quad until accepted. Reuse without reset.
      driver.hold = true
      launch(0, 1)
      driver.until(dut.io.out.valid.peek().litToBoolean)
      for (_ <- 0 until 4) driver.tick()
      dut.io.cancel.poke(true.B)
      for (_ <- 0 until 8) driver.tick()
      driver.hold = false
      driver.finish(4)
      dut.io.cancel.poke(false.B)
      launch(1, 2)
      driver.finish()
      launch(0, 0)
      driver.finish()

      // Feed the same ten quads past the eight available contexts. The seven
      // triangles consume every edge slot. Compare the same warmed arithmetic
      // and deterministic output stalls with and without the coverage work.
      val wide = Settings(mode = 2)
      val points = Vector((0, 8), (0, 0), (8, 0)) ++ (1 to 6).map(y => (8, y))
      val fan = Vector.tabulate(7)(i => part(points.head, points(i + 1), points(i + 2)))
      referenceMasks = fan.map(t =>
        TriangleRasterReference
          .raster(t, wide, g)
          .flatMap(_.samples)
          .map(s => (s.x, s.y) -> s.mask)
          .toMap
      )
      def measure(enabled: Boolean): Int = {
        driver.cycle = 0
        selected = if (enabled) 127 else 0
        driver.prepare(2, fan.head, wide)
        assert(driver.expected.size > 8)
        val polygon = dut.io.in.bits.primitive.clipPolygon.get
        if (enabled) {
          polygon.count.poke(points.size.U)
          polygon.parts.poke(selected.U)
          for ((point, (x, y)) <- polygon.points.zip(points)) {
            point.x.poke((x << g.subPixelBits).S)
            point.y.poke((y << g.subPixelBits).S)
          }
          dut.io.in.bits.primitive.clipped.clipped.poke(true.B)
          dut.io.in.bits.primitive.clipped.partCount.poke(fan.size.U)
        }
        driver.submit()
        driver.finish()
        driver.cycle
      }
      measure(false)
      val bypass = measure(false)
      val covered = measure(true)
      assert(covered == bypass, s"polygon coverage increased cycles from $bypass to $covered")
      info(s"Clipped fan quads=${driver.accepted} bypass=$bypass covered=$covered")
    }
  }

  it should "snapshot centroid and screen-linear masks through real coverage and cancellation" in {
    simulate(new Fp32PrimitiveRasterStage(p, g)) { d =>
      val t = new Driver(d)
      val triangle = base.copy(
        coords = Vector((128, 128), (1792, 512), (256, 1792)).map { case (x, y) => (BigInt(x), BigInt(y)) },
        values = base.values.copy(linear = 3)
      )
      for (kind <- 0 to 2; mode <- 0 to 2) {
        t.prepare(kind, triangle, Settings(mode = mode), Sizes(point = 2, line = 2))
        t.expected = t.expected.map(q => CentroidRasterReference(triangle, kind, q, mode, 13, g))
        d.io.in.bits.centroidMask.poke(13.U); t.submit()
        d.io.in.bits.centroidMask.poke(0.U); d.io.in.bits.linearMask.poke(0.U); t.finish()
      }
      t.prepare(2, model = false); d.io.in.bits.primitive.clipped.primitive.varyingSlots.poke(1.U)
      d.io.in.bits.centroidMask.poke(16.U); t.submit(); t.finish(1)
      t.prepare(2, model = false); d.io.in.bits.linearMask.poke(8.U); t.submit(); t.finish(1)
      t.prepare(2, triangle, Settings(mode = 2));
      t.expected = t.expected.map(q => CentroidRasterReference(triangle, 2, q, 2, 5, g))
      d.io.in.bits.centroidMask.poke(5.U); t.hold = true; t.submit(); t.until(d.io.out.valid.peek().litToBoolean)
      d.io.cancel.poke(true.B); for (_ <- 0 until 8) t.tick(); t.hold = false; t.finish(4); d.io.cancel.poke(false.B)
      t.run(2, triangle, Settings(mode = 2))
      info(
        "CENTROID_PRIMITIVE draws=9 modes=3 primitiveKinds=3 mixedCenterCentroidFlat=true actualCoverage=true descriptorSnapshot=true rejectedMaskBeforeLaunch=true heldQuadCancellation=true exactHealthyReuse=true"
      )
    }
  }
  it should "interpolate point data and coordinates exactly and perspective line data at all sample modes with helpers and raw flat values" in {
    simulate(new Fp32PrimitiveRasterStage(p, g)) { d =>
      val t = new Driver(d); val rng = new Random(0x1ee8); var draws = 0
      for (k <- 0 to 1; mode <- 0 to 2; i <- 0 until 5) {
        val coords = Vector.fill(3)((BigInt(rng.nextInt(10 * 256) - 256), BigInt(rng.nextInt(10 * 256) - 256)))
        val tri = base.copy(coords = coords);
        t.run(k, tri, Settings(mode = mode, cull = 2), Sizes(point = 1.5 + i, line = 1.0 + i)); draws += 1
      }
      // Shader point size overrides the draw state after primitive/viewport transport.
      val point = base.copy(coords = Vector.fill(3)((BigInt(896), BigInt(1024))))
      t.prepare(0, point, z = Sizes(point = 3.25)); d.io.in.bits.state.pointSize.poke(fp(1).U)
      d.io.in.bits.primitive.clipped.primitive.vertices(0).pointSizeWritten.poke(true.B)
      d.io.in.bits.primitive.clipped.primitive.vertices(0).pointSize.poke(fp(3.25).U); t.submit(); t.finish()
      for (topology <- Seq(2, 3)) {
        t.prepare(
          1,
          base.copy(coords = Vector((BigInt(256), BigInt(512)), (BigInt(1536), BigInt(1024)), (BigInt(0), BigInt(0))))
        )
        d.io.in.bits.primitive.clipped.primitive.topology.poke(topology.U); t.submit(); t.finish()
      }
      info(
        s"PRIMITIVE_RASTER pointLineDraws=$draws modes=3 exactPointValues=true pointCoord=true shaderPointSize=true perspectiveLine=true lineTopologies=3 rawFlatNaN=true helpers=true facingAlwaysFront=true cullIgnored=true"
      )
    }
  }
  it should "interpolate visible line portions reached from extreme representable endpoints with full width weights" in {
    simulate(new Fp32PrimitiveRasterStage(p, g)) { d =>
      val t = new Driver(d)
      val minimum = -(BigInt(1) << 31); val middle = BigInt(640)
      val pairs =
        Vector(Vector((minimum, middle), (BigInt(1024), middle)), Vector((middle, minimum), (middle, BigInt(1024))))
      for (coords <- pairs; reverse <- Seq(false, true); mode <- 0 to 2) {
        val ordered = if (reverse) coords.reverse else coords
        t.run(1, base.copy(coords = ordered :+ ((BigInt(0), BigInt(0)))), Settings(mode = mode))
      }
      info(
        "PRIMITIVE_RASTER extremeLineEndpoints=true horizontalVertical=true bothDirections=true modes=3 exactCoveredAndHelperInputs=true fullWidthWeights=true sampleDepth=true"
      )
    }
  }

  it should "derive point coordinates from unrounded window positions without losing exact large viewport origins" in {
    simulate(new Fp32PrimitiveRasterStage(p, g)) { d =>
      val t = new Driver(d)
      val cases = Vector(
        (Vector.fill(3)((BigInt(341), BigInt(683))), Vector(1.3333333, 2.6666667), (0, 0)),
        (
          Vector.fill(3)((BigInt(0), BigInt(0))),
          Vector(math.scalb(1.0, 31), math.scalb(1.0, 31)),
          (Int.MinValue, Int.MinValue)
        )
      )
      for ((coords, values, origin) <- cases) {
        t.prepare(0, base.copy(coords = coords), z = Sizes(point = 4))
        val local = values.map(v => Fp32ViewportReference.decode(fp(v))); t.exactLocal = Some((local(0), local(1)));
        t.origin = origin
        val q = d.io.in.bits.primitive; q.viewport.x.poke(origin._1.S); q.viewport.y.poke(origin._2.S)
        for ((target, e) <- Seq(q.vertices(0).localX -> local(0), q.vertices(0).localY -> local(1))) {
          target.negative.poke(e.sign.B); target.exponent.poke(e.exponent.S); target.significand.poke(e.sig.U)
        }
        t.submit(); t.finish()
      }
      info(
        "PRIMITIVE_RASTER unroundedPointCoord=true fractionalWindow=true exactLargeIntegerOrigin=true noOriginCancellationLoss=true"
      )
    }
  }
  it should "reject invalid sizes metadata and unsafe numeric overlap while culling signed64 outside bounds without narrowing" in {
    simulate(new Fp32PrimitiveRasterStage(p, g)) { d =>
      val t = new Driver(d)
      for (
        change <- Seq[() => Unit](
          () => d.io.in.bits.state.lineWidth.poke(fp(-1).U),
          () => d.io.in.bits.state.pointSize.poke(BigInt("7fc00000", 16).U),
          () => d.io.in.bits.primitive.clipped.primitive.vertexCount.poke(3.U),
          () => d.io.in.bits.primitive.clipped.primitive.topology.poke(6.U)
        )
      ) { t.prepare(1, model = false); change(); t.submit(); t.finish(1) }
      val far = base.copy(coords = base.coords.map { case (x, y) => (x + (BigInt(1) << 40), y + (BigInt(1) << 40)) })
      t.prepare(1, far, model = false); t.submit(); t.finish()
      val unsafe = base.copy(coords =
        Vector((-(BigInt(1) << 40), BigInt(0)), (BigInt(1) << 40, BigInt(256)), (BigInt(0), BigInt(0)))
      )
      t.prepare(1, unsafe, model = false); t.submit(); t.finish(7)
      // Expanding full signed-64 endpoints by the line margin must not wrap
      // them into a false outside-bounds success before narrowing is checked.
      val widest = base.copy(coords =
        Vector((-(BigInt(1) << 63), BigInt(640)), ((BigInt(1) << 63) - 1, BigInt(640)), (BigInt(0), BigInt(0)))
      )
      t.prepare(1, widest, model = false); t.submit(); t.finish(7)
      t.run(0)
      info(
        "PRIMITIVE_RASTER invalidSizes=true invalidMetadata=true signed64BoundsCull=true marginCarries=true widestOverlapFault=true checkedNarrowing=true numericFault=true healthyReuse=true"
      )
    }
  }
  it should "retain offered quads and drain point-coordinate arithmetic or line coverage on cancellation" in {
    simulate(new Fp32PrimitiveRasterStage(p, g)) { d =>
      val t = new Driver(d)
      for (k <- 0 to 1) {
        t.prepare(
          k,
          base.copy(coords = Vector((BigInt(256), BigInt(256)), (BigInt(1536), BigInt(1536)), (BigInt(0), BigInt(0)))),
          Settings(mode = 2),
          Sizes(point = 3)
        )
        t.hold = true; t.submit(); t.until(d.io.out.valid.peek().litToBoolean); d.io.cancel.poke(true.B);
        for (_ <- 0 until 9) t.tick(); t.hold = false; t.finish(4); d.io.cancel.poke(false.B)
        t.prepare(k); t.submit(); for (_ <- 0 until 7) t.tick(); d.io.cancel.poke(true.B); t.tick();
        d.io.cancel.poke(false.B); t.finish(4)
      }
      t.run(0)
      info(
        "PRIMITIVE_RASTER heldPointLineQuads=true cancelledCoordinateMath=true cancelledCoverage=true immutableCompletion=true drainBeforeReuse=true"
      )
    }
  }
}
