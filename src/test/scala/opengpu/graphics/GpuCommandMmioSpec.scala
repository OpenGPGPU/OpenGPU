package opengpu.graphics

import chisel3._
import opengpu.command.GpuCommandOpcode
import opengpu.config.GpuConfig
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec

class GpuCommandMmioSpec extends AnyFlatSpec {
  behavior of "GpuCommandMmio"

  it should "reject VM mutations until staged, executing, completing and resetting owners retire" in {
    simulate(new GpuCommandMmio(GpuConfig(lanes = 4, warps = 2), protectVmState = true)) { dut =>
      dut.io.reg.req.valid.poke(false.B); dut.io.reg.resp.ready.poke(true.B)
      dut.io.command.ready.poke(false.B); dut.io.completion.valid.poke(false.B)
      dut.io.completion.bits.poke(0.U.asTypeOf(dut.io.completion.bits))
      dut.io.resetDone.poke(false.B); dut.io.vmContextIdle.get.poke(false.B)
      dut.reset.poke(true.B); dut.clock.step(); dut.reset.poke(false.B)
      var vector = BigInt(0); var instruction = BigInt(0)
      def mutation(address: Int, value: BigInt, allowed: Boolean): Unit = {
        dut.io.reg.req.bits.addr.poke(address.U)
        dut.io.reg.req.bits.data.poke(value.U); dut.io.reg.req.bits.strb.poke(15.U)
        dut.io.reg.req.bits.isWrite.poke(true.B); dut.io.reg.req.valid.poke(true.B)
        dut.io.reg.req.ready.expect(true.B)
        dut.io.reg.resp.bits.ok.expect(allowed.B)
        dut.clock.step(); dut.io.reg.req.valid.poke(false.B)
        if (allowed && address == GpuCommandMmioRegs.VECTOR_SATP) vector = value
        if (allowed && address == GpuCommandMmioRegs.INSTRUCTION_SATP) instruction = value
        dut.io.vectorSatp.expect(vector.U); dut.io.instructionSatp.expect(instruction.U)
        if (address == GpuCommandMmioRegs.TLB_FLUSH) dut.io.tlbFlush.valid.expect(allowed.B)
      }
      def rejectAll(): Unit = {
        mutation(GpuCommandMmioRegs.VECTOR_SATP, 0x80000100L, false)
        mutation(GpuCommandMmioRegs.INSTRUCTION_SATP, 0x80000200L, false)
        mutation(GpuCommandMmioRegs.TLB_FLUSH, 1, false)
      }
      assert((read(dut, GpuCommandMmioRegs.STATUS) & 0x20) != 0)
      rejectAll() // External CU, graphics or memory ownership.
      dut.io.vmContextIdle.get.poke(true.B)
      assert((read(dut, GpuCommandMmioRegs.STATUS) & 0x20) == 0)
      mutation(GpuCommandMmioRegs.VECTOR_SATP, 0x80000030L, true)
      mutation(GpuCommandMmioRegs.INSTRUCTION_SATP, 0x80000040L, true)
      mutation(GpuCommandMmioRegs.TLB_FLUSH, 1, true)
      write(dut, GpuCommandMmioRegs.SUBMIT, 1)
      dut.io.command.valid.expect(true.B)
      assert((read(dut, GpuCommandMmioRegs.STATUS) & 0x20) != 0)
      rejectAll() // Staged commands already belong to the old context.
      dut.io.command.ready.poke(true.B); dut.clock.step()
      dut.io.vmContextIdle.get.poke(false.B)
      rejectAll() // Executing command after the staging FIFO empties.
      dut.io.vmContextIdle.get.poke(true.B)
      dut.io.completion.valid.poke(true.B)
      mutation(GpuCommandMmioRegs.VECTOR_SATP, 0x80000300L, false)
      dut.io.completion.valid.poke(false.B)
      rejectAll() // Completion arriving on the write cycle, then held for POP.
      write(dut, GpuCommandMmioRegs.COMPLETION_POP, 1)
      mutation(GpuCommandMmioRegs.VECTOR_SATP, 0x80000300L, true)
      write(dut, GpuCommandMmioRegs.RESET, 1)
      rejectAll()
      dut.io.resetDone.poke(true.B); dut.clock.step(); dut.io.resetDone.poke(false.B)
      mutation(GpuCommandMmioRegs.INSTRUCTION_SATP, 0x80000400L, true)
      mutation(GpuCommandMmioRegs.TLB_FLUSH, 1, true)
    }
  }

  for ((lanes, warps, banks, cus) <- Seq((4, 2, 2, 1), (4, 2, 2, 2), (4, 2, 8, 4), (16, 8, 8, 4))) {
    it should s"report immutable shader resources lanes=$lanes warps=$warps banks=$banks CUs=$cus" in {
      simulate(
        new GpuCommandMmio(
          GpuConfig(lanes = lanes, warps = warps),
          shaderComputeUnits = cus,
          shaderKernargBanks = banks
        )
      ) { dut =>
        dut.io.reg.req.valid.poke(false.B)
        dut.io.reg.resp.ready.poke(true.B)
        dut.io.command.ready.poke(false.B)
        dut.io.completion.valid.poke(false.B)
        dut.io.completion.bits.poke(0.U.asTypeOf(dut.io.completion.bits))
        dut.io.resetDone.poke(false.B)
        dut.reset.poke(true.B); dut.clock.step(); dut.reset.poke(false.B)
        val expected = BigInt(lanes) | (BigInt(warps) << 8) |
          (BigInt(banks) << 16) | (BigInt(cus) << 24)
        assert(read(dut, GpuCommandMmioRegs.SHADER_CONFIG) == expected)
        dut.io.reg.resp.bits.ok.expect(true.B)
        write(dut, GpuCommandMmioRegs.SHADER_CONFIG, BigInt("ffffffff", 16))
        assert(read(dut, GpuCommandMmioRegs.SHADER_CONFIG) == expected)
      }
    }
  }

  private def write(dut: GpuCommandMmio, address: Int, data: BigInt): Unit = {
    dut.io.reg.req.bits.addr.poke(address.U)
    dut.io.reg.req.bits.data.poke(data.U)
    dut.io.reg.req.bits.strb.poke(0xf.U)
    dut.io.reg.req.bits.isWrite.poke(true.B)
    dut.io.reg.req.valid.poke(true.B)
    dut.clock.step()
    dut.io.reg.req.valid.poke(false.B)
  }

  private def read(dut: GpuCommandMmio, address: Int): BigInt = {
    dut.io.reg.req.bits.addr.poke(address.U)
    dut.io.reg.req.bits.data.poke(0.U)
    dut.io.reg.req.bits.strb.poke(0xf.U)
    dut.io.reg.req.bits.isWrite.poke(false.B)
    dut.io.reg.req.valid.poke(true.B)
    dut.io.reg.resp.valid.expect(true.B)
    val result = dut.io.reg.resp.bits.data.peek().litValue
    dut.clock.step()
    dut.io.reg.req.valid.poke(false.B)
    result
  }

  it should "snapshot commands and retain completions until software pops them" in {
    simulate(new GpuCommandMmio(GpuConfig(lanes = 4, warps = 2), queueDepth = 2)) { dut =>
      dut.io.reg.req.valid.poke(false.B)
      dut.io.reg.resp.ready.poke(true.B)
      dut.io.command.ready.poke(false.B)
      dut.io.completion.valid.poke(false.B)
      dut.io.completion.bits.poke(0.U.asTypeOf(dut.io.completion.bits))
      dut.reset.poke(true.B); dut.clock.step(); dut.reset.poke(false.B)

      write(dut, GpuCommandMmioRegs.COMMAND_ID, 0x2a)
      write(dut, GpuCommandMmioRegs.OPCODE, GpuCommandOpcode.stridedCopy.litValue)
      write(dut, GpuCommandMmioRegs.SOURCE, 0x1000)
      write(dut, GpuCommandMmioRegs.DESTINATION, 0x4000)
      write(dut, GpuCommandMmioRegs.WIDTH, 128)
      write(dut, GpuCommandMmioRegs.HEIGHT, 7)
      write(dut, GpuCommandMmioRegs.SOURCE_STRIDE, 192)
      write(dut, GpuCommandMmioRegs.DESTINATION_STRIDE, 256)
      write(dut, GpuCommandMmioRegs.FLAGS, 0x7)
      write(dut, GpuCommandMmioRegs.DMA_DEPENDENCY, 0x5502)
      write(dut, GpuCommandMmioRegs.WAIT_EVENT, 0x0321)
      write(dut, GpuCommandMmioRegs.SIGNAL_EVENT, 0x0443)
      write(dut, GpuCommandMmioRegs.SAMPLE_MODE, 2)
      write(dut, GpuCommandMmioRegs.SUBMIT, 1)

      assert(read(dut, GpuCommandMmioRegs.SAMPLE_MODE) == 2L, "the resolve sample mode must round-trip")
      dut.io.command.valid.expect(true.B)
      dut.io.command.bits.commandId.expect(0x2a.U)
      dut.io.command.bits.opcode.expect(GpuCommandOpcode.stridedCopy)
      dut.io.command.bits.sourceAddress.expect(0x1000.U)
      dut.io.command.bits.destinationAddress.expect(0x4000.U)
      dut.io.command.bits.widthBytes.expect(128.U)
      dut.io.command.bits.height.expect(7.U)
      dut.io.command.bits.sourceStride.expect(192.U)
      dut.io.command.bits.destinationStride.expect(256.U)
      dut.io.command.bits.waitForDma.expect(true.B)
      dut.io.command.bits.dmaSource.expect(2.U)
      dut.io.command.bits.dmaDescriptorId.expect(0x55.U)
      dut.io.command.bits.waitForEvent.expect(true.B)
      dut.io.command.bits.waitEventId.expect(0x21.U)
      dut.io.command.bits.waitEventGeneration.expect(3.U)
      dut.io.command.bits.signalEvent.expect(true.B)
      dut.io.command.bits.signalEventId.expect(0x43.U)
      dut.io.command.bits.signalEventGeneration.expect(4.U)
      dut.io.command.bits.sampleMode.expect(2.U)
      dut.io.command.ready.poke(true.B)
      dut.clock.step()
      dut.io.command.ready.poke(false.B)

      dut.io.completion.bits.commandId.poke(0x2a.U)
      dut.io.completion.bits.opcode.poke(GpuCommandOpcode.stridedCopy)
      dut.io.completion.bits.status.poke(0.U)
      dut.io.completion.bits.success.poke(true.B)
      dut.io.completion.bits.bytesProcessed.poke("h1234567887654321".U)
      dut.io.completion.valid.poke(true.B)
      dut.io.completion.ready.expect(true.B)
      dut.io.completionEvent.expect(true.B)
      dut.clock.step()
      dut.io.completion.valid.poke(false.B)

      assert((read(dut, GpuCommandMmioRegs.STATUS) & 0x2) != 0)
      val meta = read(dut, GpuCommandMmioRegs.COMPLETION)
      assert((meta & 0xff) == 0x2a)
      assert(((meta >> 8) & 0x7) == GpuCommandOpcode.stridedCopy.litValue)
      assert(((meta >> 15) & 1) == 1)
      assert(read(dut, GpuCommandMmioRegs.COMPLETION_BYTES_LO) == 0x87654321L)
      assert(read(dut, GpuCommandMmioRegs.COMPLETION_BYTES_HI) == 0x12345678L)

      write(dut, GpuCommandMmioRegs.COMPLETION_POP, 1)
      assert((read(dut, GpuCommandMmioRegs.STATUS) & 0x2) == 0)
    }
  }

  it should "decode full and scoped TLB flush requests" in {
    simulate(new GpuCommandMmio(GpuConfig(lanes = 4, warps = 2))) { dut =>
      dut.io.reg.req.valid.poke(false.B)
      dut.io.reg.resp.ready.poke(true.B)
      dut.io.command.ready.poke(false.B)
      dut.io.completion.valid.poke(false.B)
      dut.io.completion.bits.poke(0.U.asTypeOf(dut.io.completion.bits))
      dut.reset.poke(true.B); dut.clock.step(); dut.reset.poke(false.B)

      // A full flush sets no scope bit.
      write(dut, GpuCommandMmioRegs.TLB_FLUSH, GpuCommandMmioRegs.TLB_FLUSH_FULL)
      dut.io.tlbFlush.valid.expect(true.B)
      dut.io.tlbFlush.bits.asidValid.expect(false.B)
      dut.io.tlbFlush.bits.virtualPageNumberValid.expect(false.B)
      dut.clock.step()
      dut.io.tlbFlush.valid.expect(false.B)

      // ASID-scoped flush carries the 9-bit ASID.
      val asid = 0x155
      val asidField = BigInt(
        GpuCommandMmioRegs.TLB_FLUSH_ASID |
          (asid << GpuCommandMmioRegs.TLB_FLUSH_ASID_SHIFT)
      )
      write(dut, GpuCommandMmioRegs.TLB_FLUSH, asidField)
      dut.io.tlbFlush.valid.expect(true.B)
      dut.io.tlbFlush.bits.asidValid.expect(true.B)
      dut.io.tlbFlush.bits.asid.expect(asid.U)
      dut.io.tlbFlush.bits.virtualPageNumberValid.expect(false.B)
      dut.clock.step()

      // VPN-scoped flush carries the 20-bit VPN.
      val vpn = 0xabcde
      val vpnField = BigInt(GpuCommandMmioRegs.TLB_FLUSH_VPN) |
        (BigInt(vpn) << GpuCommandMmioRegs.TLB_FLUSH_VPN_SHIFT)
      write(dut, GpuCommandMmioRegs.TLB_FLUSH, vpnField)
      dut.io.tlbFlush.valid.expect(true.B)
      dut.io.tlbFlush.bits.virtualPageNumberValid.expect(true.B)
      dut.io.tlbFlush.bits.virtualPageNumber.expect(vpn.U)
      dut.io.tlbFlush.bits.asidValid.expect(false.B)
      dut.clock.step()

      // The two scopes combine; a set full-flush bit dominates them.
      write(dut, GpuCommandMmioRegs.TLB_FLUSH, asidField | vpnField)
      dut.io.tlbFlush.valid.expect(true.B)
      dut.io.tlbFlush.bits.asidValid.expect(true.B)
      dut.io.tlbFlush.bits.virtualPageNumberValid.expect(true.B)
      dut.clock.step()
      write(dut, GpuCommandMmioRegs.TLB_FLUSH, GpuCommandMmioRegs.TLB_FLUSH_FULL | GpuCommandMmioRegs.TLB_FLUSH_ASID)
      dut.io.tlbFlush.valid.expect(true.B)
      dut.io.tlbFlush.bits.asidValid.expect(false.B)
      dut.io.tlbFlush.bits.virtualPageNumberValid.expect(false.B)
      dut.clock.step()

      // A write with no field set is a no-op.
      write(dut, GpuCommandMmioRegs.TLB_FLUSH, 0)
      dut.io.tlbFlush.valid.expect(false.B)
    }
  }

  it should "report a sticky overflow when software submits to a full queue" in {
    simulate(new GpuCommandMmio(queueDepth = 1)) { dut =>
      dut.io.reg.req.valid.poke(false.B)
      dut.io.reg.resp.ready.poke(true.B)
      dut.io.command.ready.poke(false.B)
      dut.io.completion.valid.poke(false.B)
      dut.io.completion.bits.poke(0.U.asTypeOf(dut.io.completion.bits))
      dut.reset.poke(true.B); dut.clock.step(); dut.reset.poke(false.B)

      write(dut, GpuCommandMmioRegs.SUBMIT, 1)
      write(dut, GpuCommandMmioRegs.SUBMIT, 1)
      assert((read(dut, GpuCommandMmioRegs.STATUS) & 0x4) != 0)
      write(dut, GpuCommandMmioRegs.STATUS, 0x4)
      assert((read(dut, GpuCommandMmioRegs.STATUS) & 0x4) == 0)
    }
  }

  it should "retain the visible completion while a second result is backpressured" in {
    simulate(new GpuCommandMmio(GpuConfig(lanes = 4, warps = 2), queueDepth = 2)) { dut =>
      dut.io.reg.req.valid.poke(false.B)
      dut.io.reg.resp.ready.poke(true.B)
      dut.io.command.ready.poke(false.B)
      dut.io.completion.valid.poke(false.B)
      dut.io.completion.bits.poke(0.U.asTypeOf(dut.io.completion.bits))
      dut.io.resetDone.poke(false.B)
      dut.reset.poke(true.B); dut.clock.step(); dut.reset.poke(false.B)

      def offer(id: Int, status: Int, success: Boolean): Unit = {
        dut.io.completion.bits.commandId.poke(id.U)
        dut.io.completion.bits.opcode.poke(GpuCommandOpcode.render)
        dut.io.completion.bits.status.poke(status.U)
        dut.io.completion.bits.success.poke(success.B)
        dut.io.completion.bits.bytesProcessed.poke(64.U)
        dut.io.completion.valid.poke(true.B)
      }

      // First completion occupies the slot.
      offer(0x21, status = 2, success = false)
      dut.io.completion.ready.expect(true.B)
      dut.clock.step()
      assert((read(dut, GpuCommandMmioRegs.STATUS) & 0x2) != 0)
      val first = read(dut, GpuCommandMmioRegs.COMPLETION)
      assert((first & 0xff) == 0x21)
      assert(((first >> 11) & 0xf) == 2)
      assert(((first >> 15) & 1) == 0)

      // A second result must stall; the visible payload stays the first job.
      offer(0x31, status = 0, success = true)
      dut.io.completion.ready.expect(false.B)
      dut.clock.step(4)
      dut.io.completion.ready.expect(false.B)
      dut.io.completion.valid.expect(true.B)
      assert((read(dut, GpuCommandMmioRegs.COMPLETION) & 0xff) == 0x21)
      assert(((read(dut, GpuCommandMmioRegs.COMPLETION) >> 11) & 0xf) == 2)

      // POP retires the first result and admits the held second on the same
      // cycle the register write pulse is observed.
      write(dut, GpuCommandMmioRegs.COMPLETION_POP, 1)
      dut.io.completion.valid.poke(false.B)
      assert((read(dut, GpuCommandMmioRegs.STATUS) & 0x2) != 0)
      val second = read(dut, GpuCommandMmioRegs.COMPLETION)
      assert((second & 0xff) == 0x31)
      assert(((second >> 15) & 1) == 1)
    }
  }

  it should "log accepted failures once without blocking completion retirement" in {
    import GpuCommandMmioRegs._
    simulate(new GpuCommandMmio(GpuConfig(lanes = 4, warps = 2), queueDepth = 2)) { dut =>
      dut.io.reg.req.valid.poke(false.B); dut.io.reg.resp.ready.poke(true.B)
      dut.io.command.ready.poke(false.B); dut.io.resetDone.poke(false.B)
      val result = dut.io.completion
      result.valid.poke(false.B)
      dut.reset.poke(true.B); dut.clock.step(); dut.reset.poke(false.B)
      assert(read(dut, FAULT_MAGIC) == 0x47444601)
      def offer(id: Int, success: Boolean = false): Unit = {
        result.bits.commandId.poke(id.U); result.bits.opcode.poke(14.U)
        result.bits.status.poke((if (success) 0 else 5).U); result.bits.success.poke(success.B)
        result.bits.bytesProcessed.poke(((BigInt(id) << 32) + id + 10).U)
        result.valid.poke(true.B)
      }
      offer(0, success = true); result.ready.expect(true.B); dut.clock.step()
      offer(1); result.ready.expect(false.B); dut.clock.step(4)
      assert(read(dut, FAULT_STATUS) == 0)
      for (id <- 1 to 9) {
        offer(id)
        write(dut, COMPLETION_POP, 1)
        result.valid.poke(false.B)
        assert(read(dut, COMPLETION) == (0x12e00 | id))
        assert(read(dut, FAULT_STATUS) == (if (id < 8) id else if (id == 8) 24 else 56))
      }
      var previous = BigInt(0)
      for (id <- 1 to 8) {
        assert(read(dut, FAULT_COMPLETION) == (0x12e00 | id))
        assert(read(dut, FAULT_BYTES_LO) == id + 10 && read(dut, FAULT_BYTES_HI) == id)
        val time = read(dut, FAULT_TIME_LO)
        assert(time > previous && read(dut, FAULT_TIME_HI) == 0)
        previous = time
        assert(read(dut, FAULT_TIME_LO) == time)
        write(dut, FAULT_POP, 1)
        assert(read(dut, FAULT_STATUS) == (if (id == 8) 0 else 40 - id))
        dut.io.completionPending.expect(true.B)
      }
      for (addr <- FAULT_COMPLETION to FAULT_POP by 4) assert(read(dut, addr) == 0)
      offer(10); write(dut, COMPLETION_POP, 1); result.valid.poke(false.B)
      assert(read(dut, FAULT_STATUS) == 1)
      write(dut, RESET, 1)
      offer(11); result.ready.expect(true.B); dut.clock.step(); result.valid.poke(false.B)
      dut.io.resetDone.poke(true.B); dut.clock.step(); dut.io.resetDone.poke(false.B)
      assert(read(dut, FAULT_STATUS) == 0 && read(dut, FAULT_COMPLETION) == 0)
    }
  }

  it should "drain staged commands, reject submissions and drop completions during reset" in {
    simulate(new GpuCommandMmio(GpuConfig(lanes = 4, warps = 2), queueDepth = 2)) { dut =>
      dut.io.reg.req.valid.poke(false.B)
      dut.io.reg.resp.ready.poke(true.B)
      dut.io.command.ready.poke(false.B)
      dut.io.completion.valid.poke(false.B)
      dut.io.completion.bits.poke(0.U.asTypeOf(dut.io.completion.bits))
      dut.io.resetDone.poke(false.B)
      dut.reset.poke(true.B); dut.clock.step(); dut.reset.poke(false.B)

      // Stage one command so the reset has queued work to discard.
      write(dut, GpuCommandMmioRegs.COMMAND_ID, 0x11)
      write(dut, GpuCommandMmioRegs.OPCODE, GpuCommandOpcode.fill.litValue)
      write(dut, GpuCommandMmioRegs.SUBMIT, 1)
      dut.io.command.valid.expect(true.B)

      write(dut, GpuCommandMmioRegs.RESET, 1)
      dut.io.resetActive.expect(true.B)
      assert((read(dut, GpuCommandMmioRegs.STATUS) & 0x8) != 0)
      // The staged command drains into the bit bucket instead of dispatching.
      dut.io.command.valid.expect(false.B)
      dut.clock.step()

      // Submissions while reset is held are refused with a sticky diagnostic.
      write(dut, GpuCommandMmioRegs.SUBMIT, 1)
      assert((read(dut, GpuCommandMmioRegs.STATUS) & 0x10) != 0)
      dut.io.command.valid.expect(false.B)

      // A late completion from the aborted stream is consumed and discarded.
      dut.io.completion.bits.commandId.poke(0x11.U)
      dut.io.completion.bits.opcode.poke(GpuCommandOpcode.fill)
      dut.io.completion.bits.status.poke(0.U)
      dut.io.completion.bits.success.poke(true.B)
      dut.io.completion.valid.poke(true.B)
      dut.io.completion.ready.expect(true.B)
      dut.io.completionEvent.expect(false.B)
      dut.clock.step(); dut.io.completion.valid.poke(false.B)
      assert((read(dut, GpuCommandMmioRegs.STATUS) & 0x2) == 0)

      // The system's drain acknowledgement ends the reset and raises the IRQ.
      dut.io.resetDone.poke(true.B)
      dut.io.completionEvent.expect(true.B)
      dut.clock.step(); dut.io.resetDone.poke(false.B)
      dut.io.resetActive.expect(false.B)
      assert((read(dut, GpuCommandMmioRegs.STATUS) & 0x8) == 0)
      write(dut, GpuCommandMmioRegs.STATUS, 0x10)
      assert((read(dut, GpuCommandMmioRegs.STATUS) & 0x10) == 0)

      // Normal submission resumes from an empty slot.
      write(dut, GpuCommandMmioRegs.COMMAND_ID, 0x22)
      write(dut, GpuCommandMmioRegs.SUBMIT, 1)
      dut.io.command.valid.expect(true.B)
      dut.io.command.bits.commandId.expect(0x22.U)
    }
  }
}
