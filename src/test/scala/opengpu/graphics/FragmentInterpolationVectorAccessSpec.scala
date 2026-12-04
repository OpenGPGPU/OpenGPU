package opengpu.graphics

import chisel3._
import opengpu.config.GpuConfig
import opengpu.core.frontend.decode.FullInstructionDecoder
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec

private[graphics] object FragmentInterpolationTestCode {
  def interpolate(mode: Int, vd: Int, component: Int, position: Int): BigInt =
    (BigInt(FragmentInterpolationOpcode.function) << 26) | (BigInt(1) << 25) | (BigInt(position) << 20) |
      (BigInt(component) << 15) | (BigInt(mode) << 12) | (BigInt(vd) << 7) | 0x2b
}

class FragmentInterpolationVectorAccessSpec extends AnyFlatSpec {
  import FragmentInterpolationLocationMode.{center, centroid, offset, sample}
  import FragmentInterpolationQueryStatus.{cancelled, invalid, ok}
  import FragmentInterpolationTestCode.interpolate
  import WindowRecordTest.zero

  it should "admit interpolation only with the bound decoder profile and a legal offset pair" in {
    simulate(new FullInstructionDecoder(fragmentInterpolationAvailable = true)) { d =>
      val io = d.io
      io.fragmentInterpolationEnabled.get.poke(true.B)
      for (mode <- center to offset) {
        io.instruction.poke(interpolate(mode, 3, 2, 4).U)
        io.decoded.legal.expect(true.B)
        io.decoded.vector.readsVs1.expect(true.B)
        io.decoded.vector.readsVs2.expect((mode == sample || mode == offset).B)
        io.decoded.vector.readsVs2Pair.expect((mode == offset).B)
        io.decoded.vector.writesVd.expect(true.B)
      }
      io.instruction.poke(interpolate(offset, 3, 2, 31).U)
      io.decoded.legal.expect(false.B)
      io.instruction.poke(interpolate(centroid, 3, 2, 0).U)
      io.fragmentInterpolationEnabled.get.poke(false.B)
      io.decoded.legal.expect(false.B)
    }
  }

  it should "use logical launch bases and retire exactly the qualified lanes through stalls and cancellation" in {
    val config = GpuConfig(lanes = 16, warps = 8)
    simulate(new FragmentInterpolationVectorAccess(config)) { d =>
      val io = d.io
      zero(io)
      d.reset.poke(true.B); d.clock.step(); d.reset.poke(false.B)
      io.in.ready.expect(false.B)
      io.start.poke(true.B); d.clock.step(); io.start.poke(false.B)

      def start(warp: Int, base: Int, mask: Int): Unit = {
        io.warpStart.bits.warp.poke(warp.U)
        io.warpStart.bits.localInvocationBase.poke(base.U)
        io.warpStart.bits.mask.poke(mask.U)
        io.warpStart.valid.poke(true.B); d.clock.step(); io.warpStart.valid.poke(false.B)
      }
      def end(warp: Int): Unit = {
        io.warpEnd.bits.poke(warp.U)
        io.warpEnd.valid.poke(true.B); d.clock.step(); io.warpEnd.valid.poke(false.B)
      }
      def issue(warp: Int, mask: Int, component: BigInt = 63): Unit = {
        val in = io.in.bits
        in.executionMask.poke(mask.U)
        in.issued.decode.activeMask.poke("hffff".U)
        in.issued.decode.warpId.poke(warp.U)
        in.issued.decode.instruction.poke(interpolate(offset, 3, 2, 4).U)
        in.issued.decode.pc.poke("h1024".U)
        for (lane <- 0 until config.lanes) {
          in.issued
            .vs1Data(lane)
            .poke((if (lane == 0) component else if (lane == 14) BigInt(5) else BigInt("ffffffff", 16)).U)
          in.issued.vs2Data(lane).poke("h3e800000".U)
          in.issued.vs2OddData(lane).poke("hbe800000".U)
          in.issued.oldVdData(lane).poke((100 + lane).U)
        }
        io.in.ready.expect(true.B)
        io.in.valid.poke(true.B); d.clock.step(); io.in.valid.poke(false.B)
        zero(in)
        d.clock.step()
      }
      def request(warp: Int, base: Int, mask: Int): Unit = {
        val req = io.request
        req.valid.expect(true.B)
        req.bits.warp.expect(warp.U)
        req.bits.localInvocationBase.expect(base.U)
        req.bits.mask.expect(mask.U)
        req.bits.mode.expect(offset.U)
        req.bits.components(0).expect(63.U)
        req.bits.x(0).expect("h3e800000".U)
        req.bits.y(0).expect("hbe800000".U)
        val held = req.bits.peek().litValue
        d.clock.step(2); req.valid.expect(true.B); assert(req.bits.peek().litValue == held)
        req.ready.poke(true.B); d.clock.step(); req.ready.poke(false.B)
      }
      def complete(warp: Int, mask: Int): Unit = {
        io.reply.ready.expect(true.B)
        io.reply.bits.warp.poke(warp.U)
        io.reply.bits.status.poke(ok.U)
        io.reply.bits.retired.poke(mask.U)
        io.reply.bits.values(0).poke("h40800000".U)
        io.reply.bits.values(14).poke("h41000000".U)
        io.reply.valid.poke(true.B); d.clock.step(); io.reply.valid.poke(false.B)
      }
      def commit(warp: Int, status: Int, values: Map[Int, BigInt] = Map.empty): Unit = {
        val result = io.commit
        io.status.expect(status.U)
        result.valid.expect(true.B)
        result.bits.writesVd.expect((status == ok).B)
        result.bits.writeback.warpId.expect(warp.U)
        result.bits.writeback.vd.expect(3.U)
        result.bits.pc.expect("h1024".U)
        for (lane <- 0 until config.lanes)
          result.bits.writeback.data(lane).expect(values.getOrElse(lane, BigInt(100 + lane)).U)
        val held = result.bits.peek().litValue
        d.clock.step(2); result.valid.expect(true.B); assert(result.bits.peek().litValue == held)
        result.ready.poke(true.B); d.clock.step(); result.ready.poke(false.B)
      }

      start(6, 16, 0xffff)
      start(1, 112, 0x4fff)
      issue(1, 0x4001); request(1, 112, 0x4001); complete(1, 0x4001)
      commit(1, ok, Map(0 -> BigInt("40800000", 16), 14 -> BigInt("41000000", 16)))
      issue(1, 1, BigInt("80000040", 16)); io.request.valid.expect(false.B); commit(1, invalid)
      issue(1, 0x8000); io.request.valid.expect(false.B); commit(1, invalid)
      issue(1, 0); io.request.valid.expect(false.B); commit(1, ok)
      issue(6, 0x4001); request(6, 16, 0x4001); complete(6, 1); commit(6, invalid)
      end(6)
      issue(6, 1); io.request.valid.expect(false.B); commit(6, invalid)
      start(6, 48, 0xffff)
      issue(6, 1)
      io.cancel.poke(true.B)
      request(6, 48, 1)
      io.cancel.poke(false.B)
      complete(6, 1); commit(6, cancelled)

      end(1); end(6)
      io.end.poke(true.B); d.clock.step(); io.end.poke(false.B)
      io.enabled.expect(false.B); io.busy.expect(false.B); io.in.ready.expect(false.B)
    }
  }
}
