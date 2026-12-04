package opengpu.graphics

import chisel3._
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec

class RasterInterpolationContextSpec extends AnyFlatSpec {
  import TriangleRasterReference.{base, primitive, raster, state, zero, Settings}

  private val shader = VertexShaderStageConfig(VertexInputFetchConfig(1, 1), 2)
  private val graphics = GraphicsConfig(screenWidth = 4, screenHeight = 4)

  behavior of "native raster interpolation context"

  it should "retain the original edges coverage and primitive on every held sample plane" in {
    simulate(
      new Fp32PrimitiveRasterEngine(
        shader,
        graphics,
        interpolationContexts = 2,
        sampleShading = true,
        retainInterpolation = true
      )
    ) { d =>
      zero(d.io)
      d.reset.poke(true.B)
      d.clock.step()
      d.reset.poke(false.B)

      def until(condition: => Boolean): Unit = {
        var cycles = 0
        while (!condition && cycles < 50000) { d.clock.step(); cycles += 1 }
        assert(condition, s"raster interpolation context stalled after $cycles cycles")
      }

      val triangle = base.copy(coords = Vector((64, 64), (1008, 192), (224, 992)).map { case (x, y) =>
        (BigInt(x), BigInt(y))
      })
      val trials = Vector((0, true, false), (1, true, false), (2, true, false), (2, false, false), (2, true, true))
      for (((mode, perSample, cancelFirst), attempt) <- trials.zipWithIndex) {
        val settings = Settings(width = 4, height = 4, mode = mode)
        val sequence = 11 + attempt
        val quads = raster(triangle, settings, graphics)
        val offers = quads.flatMap { q =>
          if (!perSample) Vector((q, 0))
          else (0 until (1 << mode)).filter(i => q.samples.exists(s => (s.mask & (1 << i)) != 0)).map(i => (q, i))
        }
        assert(offers.nonEmpty)
        val expected = if (cancelFirst) offers.take(1) else offers

        primitive(d.io.in.bits.primitive, triangle, sequence)
        state(d.io.in.bits.state, settings)
        d.io.perSample.get.poke(perSample.B)
        d.io.in.valid.poke(true.B)
        until(d.io.in.ready.peek().litToBoolean)
        d.clock.step()
        d.io.in.valid.poke(false.B)
        zero(d.io.in.bits)
        d.io.perSample.get.poke(false.B)

        for ((q, sample) <- expected) {
          until(d.io.out.valid.peek().litToBoolean)
          val output = d.io.out.bits
          val context = output.interpolation.get
          context.sampleMode.expect(mode.U)
          context.primitive.clipped.primitive.sequence.expect(sequence.U)
          context.primitive.clipped.primitive.primitiveId.expect(17.U)
          output.values.perSample.expect(perSample.B)
          output.values.sampleId.expect(sample.U)
          for (v <- 0 until 3) {
            context.primitive.vertices(v).screenX.expect(triangle.coords(v)._1.S)
            context.primitive.vertices(v).screenY.expect(triangle.coords(v)._2.S)
          }
          for ((raw, i) <- q.samples.zipWithIndex) {
            val lane = context.quad.lanes(i)
            lane.x.expect(raw.x.S); lane.y.expect(raw.y.S); lane.area.expect(raw.area.S)
            lane.e0.expect(raw.edges(0).S); lane.e1.expect(raw.edges(1).S); lane.e2.expect(raw.edges(2).S)
            lane.covered.expect((raw.mask != 0).B)
            lane.coverageMask.expect(raw.mask.U)
            val planeMask = if (perSample) raw.mask & (1 << sample) else raw.mask
            output.values.lanes(i).coverageMask.expect(planeMask.U)
          }
          val held = output.peek().litValue
          d.io.cancel.poke(cancelFirst.B)
          for (_ <- 0 until 3) {
            d.clock.step()
            d.io.out.valid.expect(true.B)
            assert(output.peek().litValue == held)
          }
          d.io.out.ready.poke(true.B)
          d.clock.step()
          d.io.out.ready.poke(false.B)
        }
        until(d.io.completion.valid.peek().litToBoolean)
        d.io.completion.bits.status.expect((if (cancelFirst) 4 else 0).U)
        d.io.completion.bits.outputQuads.expect(expected.size.U)
        d.io.completion.ready.poke(true.B)
        d.clock.step()
        d.io.completion.ready.poke(false.B)
        d.io.cancel.poke(false.B)
        d.io.busy.expect(false.B)
      }
    }
  }
}
