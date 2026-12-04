package opengpu.graphics

import chisel3._
import opengpu.config.GpuConfig
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec

class FragmentInterpolationBatchSpec extends AnyFlatSpec {
  import Fp32ViewportReference.fp
  import FragmentInterpolationLocationMode.{center, sample}
  import FragmentInterpolationQueryStatus.{cancelled, invalid, ok}
  import WindowRecordTest.zero

  it should "route both CUs across the full batch and retain its records through held and cancelled replies" in {
    val config = GpuConfig(lanes = 16, warps = 8)
    val p = VertexShaderStageConfig(varyings = 16)
    val g = GraphicsConfig(screenWidth = 4, screenHeight = 4, subPixelBits = 4)
    simulate(new FragmentInterpolationBatch(config, p, g, 2)) { d =>
      val bus = d.io
      zero(bus)
      d.reset.poke(true.B); d.clock.step(); d.reset.poke(false.B)
      val record = bus.capture.bits
      val primitive = record.primitive.clipped.primitive
      primitive.kind.poke(1.U); primitive.vertexCount.poke(2.U); primitive.varyingSlots.poke(16.U)
      record.primitive.vertices(1).screenX.poke(8.S); record.primitive.vertices(1).screenY.poke(8.S)
      for (v <- 0 until 2) {
        record.primitive.vertices(v).reciprocalW.exponent.poke(0.S)
        record.primitive.vertices(v).reciprocalW.significand.poke((BigInt(1) << 23).U)
      }
      for (v <- 0 until 2; c <- 0 until 64) primitive.vertices(v).varyings(c / 4)(c % 4).poke(fp(c + 128 * v).U)

      def capture(slot: Int, first: Int = 0): Unit = {
        for (i <- 0 until 4) {
          val invocation = first + 4 * slot + i
          val lane = record.quad.lanes(i)
          lane.e0.poke((128 - invocation).S); lane.e1.poke(invocation.S); lane.area.poke(128.S)
          lane.covered.poke(true.B); lane.coverageMask.poke(1.U)
        }
        bus.capture.valid.poke(true.B); d.clock.step(); bus.capture.valid.poke(false.B)
      }

      def post(
          cu: Int,
          warp: Int,
          base: BigInt,
          lanes: Seq[(Int, Int)],
          mode: Int = center,
          position: Int = 0
      ): Unit = {
        val req = bus.cu(cu).request
        zero(req.bits)
        req.bits.warp.poke(warp.U)
        req.bits.localInvocationBase.poke(base.U)
        req.bits.mask.poke(lanes.foldLeft(0)((mask, l) => mask | (1 << l._1)).U)
        req.bits.mode.poke(mode.U)
        for ((lane, component) <- lanes) {
          req.bits.components(lane).poke(component.U)
          req.bits.x(lane).poke((BigInt(position) & 0xffffffffL).U)
        }
        req.valid.poke(true.B)
      }

      def accept(cu: Int): Unit = {
        val req = bus.cu(cu).request
        req.ready.expect(true.B)
        d.clock.step(); req.valid.poke(false.B); zero(req.bits)
      }

      def reply(cu: Int, warp: Int, status: Int, values: (Int, Int)*): Unit = {
        val port = bus.cu(cu).reply
        var cycles = 0
        while (!port.valid.peek().litToBoolean && cycles < 1300) { d.clock.step(); cycles += 1 }
        port.valid.expect(true.B)
        bus.cu(1 - cu).reply.valid.expect(false.B)
        port.bits.warp.expect(warp.U)
        port.bits.status.expect(status.U)
        port.bits.retired.expect(values.foldLeft(0)((mask, v) => mask | (1 << v._1)).U)
        for ((lane, result) <- values) port.bits.values(lane).expect(fp(result).U)
        val held = port.bits.peek().litValue
        d.clock.step(3)
        port.valid.expect(true.B); assert(port.bits.peek().litValue == held)
        port.ready.poke(true.B); d.clock.step(); port.ready.poke(false.B)
      }

      post(0, 3, 2, Seq(1 -> 5, 2 -> 8, 15 -> 12))
      bus.cu(0).request.ready.expect(false.B)
      bus.busy.expect(false.B)
      for (slot <- 0 until 32) capture(slot)
      bus.invocations.expect(128.U)
      bus.executing.poke(true.B); accept(0)
      post(1, 7, 112, Seq(0 -> 63, 15 -> 62))
      bus.cu(1).request.ready.expect(false.B)
      reply(0, 3, ok, 1 -> 8, 2 -> 12, 15 -> 29)
      bus.busy.expect(true.B)
      accept(1); reply(1, 7, ok, 0 -> 175, 15 -> 189)
      bus.busy.expect(false.B)

      post(0, 3, 124, Seq(0 -> 7, 4 -> 8)); accept(0); reply(0, 3, invalid)
      post(1, 2, BigInt("ffffffff", 16), Seq(1 -> 0)); accept(1); reply(1, 2, invalid)
      post(1, 5, 0, Seq(0 -> 63, 1 -> 64)); accept(1); reply(1, 5, invalid)

      post(1, 4, 16, Seq(0 -> 0, 12 -> 5)); accept(1)
      post(0, 6, 8, Seq(0 -> 0))
      d.clock.step(13)
      bus.cancel.poke(true.B); reply(1, 4, cancelled)
      accept(0); reply(0, 6, cancelled)
      bus.busy.expect(false.B)
      bus.cancel.poke(false.B)
      bus.executing.poke(false.B)
      bus.clear.poke(true.B); d.clock.step(); bus.clear.poke(false.B)
      bus.invocations.expect(0.U)

      record.sampleMode.poke(2.U)
      capture(0, first = 32)
      bus.executing.poke(true.B)
      post(0, 1, 0, Seq(3 -> 21)); accept(0); reply(0, 1, ok, 3 -> 56)
      post(1, 0, 0, Seq(0 -> 17), sample, -1); accept(1); reply(1, 0, invalid)
      post(1, 2, 0, Seq(4 -> 1)); accept(1); reply(1, 2, invalid)
      bus.busy.expect(false.B)
    }
  }
}
