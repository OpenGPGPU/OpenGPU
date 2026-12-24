package opengpu.core.backend.register

import chisel3._
import opengpu.config.GpuConfig
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec

private class PackedVectorFile(config: GpuConfig)
    extends VectorRegisterFile(config, useBlackBox = true, synchronousReads = true) {
  val present = IO(Output(Bool()))
  present := Module(new VectorRegisterSramResources).io.present
}

class VectorOperandStoreSpec extends AnyFlatSpec {
  behavior of "The packed vector register file"

  it should "sustain four independent reads and a cross-warp write then retain all rows through reset" in {
    val config = GpuConfig()
    simulate(new PackedVectorFile(config)) { d =>
      val states = Array.fill(config.warps, 32)(BigInt(0))
      val random = new scala.util.Random(6722L)
      def read(warp: Int, reg: Int): Unit = {
        d.io.readEnable.get.poke(true.B)
        d.io.read.warpId.poke(warp.U)
        d.io.read.vs1.poke(reg.U)
        d.io.read.vs2.poke(((reg + 3) & 31).U)
        d.io.read.vs2Odd.poke(((reg + 4) & 31).U)
        d.io.read.vd.poke(((reg + 13) & 31).U)
      }
      def write(warp: Int, reg: Int): Unit = {
        val data = BigInt(512, random)
        d.io.write.valid.poke(true.B)
        d.io.write.bits.warpId.poke(warp.U)
        d.io.write.bits.vd.poke(reg.U)
        d.io.write.bits.data.poke(data.U.asTypeOf(d.io.write.bits.data))
        states(warp)(reg) = data
      }
      def check(warp: Int, reg: Int): Unit = {
        val row = states(warp)
        assert(d.io.vs1Data.peek().litValue == row(reg))
        assert(d.io.vs2Data.peek().litValue == row((reg + 3) & 31))
        assert(d.io.vs2OddData.peek().litValue == row((reg + 4) & 31))
        assert(d.io.oldVdData.peek().litValue == row((reg + 13) & 31))
        d.io.predicateMask.expect((row(0) & 65535).U)
      }

      d.io.write.valid.poke(false.B)
      d.io.readEnable.get.poke(false.B)
      d.reset.poke(true.B)
      d.clock.step(2)
      d.reset.poke(false.B)
      // Even a read of an unwritten row must leave the other warp's first write intact.
      for (warp <- 0 until config.warps; reg <- 0 until 32) {
        read((warp + 1) % config.warps, reg)
        write(warp, reg)
        d.clock.step()
      }
      for (warp <- 0 until config.warps; reg <- 0 until 32) {
        read(warp, reg)
        write((warp + 1 + (reg % 7)) % config.warps, (reg * 5) & 31)
        d.clock.step()
        check(warp, reg)
      }
      // The response must keep its original bank, contents and predicate even if the same rows are overwritten.
      read(7, 0)
      d.io.write.valid.poke(false.B)
      d.clock.step()
      check(7, 0)
      val held = d.io.vs1Data.peek().litValue
      val heldMask = states(7)(0) & 65535
      d.io.readEnable.get.poke(false.B)
      for (_ <- 0 until 3) {
        write(7, 0)
        d.clock.step()
        assert(d.io.vs1Data.peek().litValue == held)
        d.io.predicateMask.expect(heldMask.U)
      }

      d.io.write.valid.poke(false.B)
      d.reset.poke(true.B)
      d.clock.step(2)
      d.reset.poke(false.B)
      for (warp <- 0 until config.warps; reg <- 0 until 32) {
        read(warp, reg)
        d.clock.step()
        check(warp, reg)
      }
    }
  }

  for (warps <- Seq(1, 9)) {
    it should s"preserve the row and page boundaries for $warps warps" in {
      val config = GpuConfig(warps = warps, lanes = 2)
      simulate(new PackedVectorFile(config)) { d =>
        d.io.readEnable.get.poke(false.B)
        d.io.write.valid.poke(true.B)
        for (warp <- 0 until warps; reg <- Seq(0, 31)) {
          d.io.write.bits.warpId.poke(warp.U)
          d.io.write.bits.vd.poke(reg.U)
          d.io.write.bits.data(0).poke((warp * 32 + reg + 1).U)
          d.io.write.bits.data(1).poke((5000 + warp).U)
          d.clock.step()
        }
        d.io.write.valid.poke(false.B)
        d.io.readEnable.get.poke(true.B)
        for (warp <- (0 until warps).reverse; reg <- Seq(31, 0)) {
          d.io.read.warpId.poke(warp.U)
          d.io.read.vs1.poke(reg.U)
          d.clock.step()
          d.io.vs1Data(0).expect((warp * 32 + reg + 1).U)
          d.io.vs1Data(1).expect((5000 + warp).U)
          d.io.predicateMask.expect(1.U)
        }
      }
    }
  }
}
