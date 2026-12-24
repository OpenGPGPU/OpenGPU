package opengpu.system

import chisel3._
import opengpu.config.GpuConfig
import opengpu.graphics.NativeBinnedGraphicsConfig
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec

class ComputeMemoryAxiMasterSpec extends AnyFlatSpec {
  behavior of "ComputeMemoryAxiMaster"

  private def initialize(dut: ComputeMemoryAxiMaster): Unit = {
    dut.io.request.valid.poke(false.B)
    dut.io.request.bits.poke(0.U.asTypeOf(dut.io.request.bits))
    dut.io.response.ready.poke(false.B)
    dut.io.m_axi_awready.poke(false.B)
    dut.io.m_axi_wready.poke(false.B)
    dut.io.m_axi_bid.poke(0.U)
    dut.io.m_axi_bresp.poke(0.U)
    dut.io.m_axi_bvalid.poke(false.B)
    dut.io.m_axi_arready.poke(false.B)
    dut.io.m_axi_rid.poke(0.U)
    dut.io.m_axi_rdata.poke(0.U)
    dut.io.m_axi_rresp.poke(0.U)
    dut.io.m_axi_rlast.poke(false.B)
    dut.io.m_axi_rvalid.poke(false.B)
    dut.reset.poke(true.B); dut.clock.step(); dut.reset.poke(false.B)
  }

  private def submit(
      dut: ComputeMemoryAxiMaster,
      address: BigInt,
      data: BigInt,
      mask: BigInt,
      write: Boolean,
      sizeLog2: Int,
      id: Int
  ): Unit = {
    dut.io.request.bits.address.poke(address.U)
    dut.io.request.bits.writeData.poke(data.U)
    dut.io.request.bits.byteMask.poke(mask.U)
    dut.io.request.bits.isWrite.poke(write.B)
    dut.io.request.bits.sizeLog2.poke(sizeLog2.U)
    dut.io.request.bits.cacheClient.poke(false.B)
    dut.io.request.bits.cacheResident.poke(false.B)
    dut.io.request.bits.transactionId.poke(id.U)
    dut.io.request.valid.poke(true.B)
    dut.io.request.ready.expect(true.B)
    dut.clock.step()
    dut.io.request.valid.poke(false.B)
  }

  it should "convert a cache-line read into an AXI INCR burst" in {
    simulate(new ComputeMemoryAxiMaster(GpuConfig(), maxOutstanding = 16, axiDataBytes = 8)) { dut =>
      initialize(dut)
      submit(dut, 0x4000, 0, 0, write = false, sizeLog2 = 6, id = 9)

      dut.io.m_axi_arvalid.expect(true.B)
      dut.io.m_axi_arid.expect(9.U)
      dut.io.m_axi_araddr.expect(0x4000.U)
      dut.io.m_axi_arlen.expect(7.U)
      dut.io.m_axi_arsize.expect(3.U)
      dut.io.m_axi_arburst.expect(1.U)
      dut.io.m_axi_arready.poke(true.B)
      dut.clock.step()
      dut.io.m_axi_arready.poke(false.B)

      var expected = BigInt(0)
      for (beat <- 0 until 8) {
        val word = BigInt("1122334400000000", 16) + beat
        expected |= word << (beat * 64)
        dut.io.m_axi_rid.poke(9.U)
        dut.io.m_axi_rdata.poke(word.U)
        dut.io.m_axi_rresp.poke(0.U)
        dut.io.m_axi_rlast.poke((beat == 7).B)
        dut.io.m_axi_rvalid.poke(true.B)
        dut.io.m_axi_rready.expect(true.B)
        dut.clock.step()
      }
      dut.io.m_axi_rvalid.poke(false.B)

      dut.io.response.valid.expect(true.B)
      dut.io.response.bits.transactionId.expect(9.U)
      dut.io.response.bits.readData.expect(expected.U)
      dut.io.response.bits.fault.expect(false.B)
      dut.io.response.ready.poke(true.B)
      dut.clock.step()
      dut.io.request.ready.expect(true.B)
    }
  }

  it should "place a narrow word in the addressed AXI byte lanes" in {
    simulate(new ComputeMemoryAxiMaster(GpuConfig(), maxOutstanding = 8, axiDataBytes = 8)) { dut =>
      initialize(dut)
      submit(dut, 0x1004, 0xaabbccddL, 0xf, write = true, sizeLog2 = 2, id = 5)

      dut.io.m_axi_awvalid.expect(true.B)
      dut.io.m_axi_awaddr.expect(0x1004.U)
      dut.io.m_axi_awlen.expect(0.U)
      dut.io.m_axi_awsize.expect(2.U)
      dut.io.m_axi_wvalid.expect(true.B)
      dut.io.m_axi_wdata.expect(BigInt("aabbccdd00000000", 16).U)
      dut.io.m_axi_wstrb.expect(0xf0.U)
      dut.io.m_axi_wlast.expect(true.B)

      // AW and W are independent: accept data first, then the address.
      dut.io.m_axi_wready.poke(true.B)
      dut.clock.step()
      dut.io.m_axi_wready.poke(false.B)
      dut.io.m_axi_wvalid.expect(false.B)
      dut.io.m_axi_awvalid.expect(true.B)
      dut.io.m_axi_awready.poke(true.B)
      dut.clock.step()
      dut.io.m_axi_awready.poke(false.B)

      dut.io.m_axi_bid.poke(5.U)
      dut.io.m_axi_bresp.poke(2.U) // SLVERR
      dut.io.m_axi_bvalid.poke(true.B)
      dut.io.m_axi_bready.expect(true.B)
      dut.clock.step()
      dut.io.m_axi_bvalid.poke(false.B)
      dut.io.response.valid.expect(true.B)
      dut.io.response.bits.transactionId.expect(5.U)
      dut.io.response.bits.readData.expect(0.U)
      dut.io.response.bits.fault.expect(true.B)
    }
  }

  it should "extract a narrow read and hold its response under backpressure" in {
    simulate(new ComputeMemoryAxiMaster(GpuConfig(), maxOutstanding = 4, axiDataBytes = 8)) { dut =>
      initialize(dut)
      submit(dut, 0x2004, 0, 0, write = false, sizeLog2 = 2, id = 2)
      dut.io.m_axi_arready.poke(true.B)
      dut.clock.step()
      dut.io.m_axi_arready.poke(false.B)
      dut.io.m_axi_rid.poke(2.U)
      dut.io.m_axi_rdata.poke(BigInt("deadbeef55667788", 16).U)
      dut.io.m_axi_rresp.poke(0.U)
      dut.io.m_axi_rlast.poke(true.B)
      dut.io.m_axi_rvalid.poke(true.B)
      dut.clock.step()
      dut.io.m_axi_rvalid.poke(false.B)

      for (_ <- 0 until 3) {
        dut.io.response.valid.expect(true.B)
        dut.io.response.bits.readData.expect(0xdeadbeefL.U)
        dut.io.response.bits.transactionId.expect(2.U)
        // The completed reply owns a queue credit; the read engine can now
        // accept another request while this reply remains stable.
        dut.io.request.ready.expect(true.B)
        dut.clock.step()
      }
      dut.io.response.ready.poke(true.B)
      dut.clock.step()
      dut.io.request.ready.expect(true.B)
    }
  }
  for (bytes <- Seq(4, 16, 32, 64)) {
    it should s"preserve narrow-word lanes and acknowledgements on ${bytes * 8}-bit AXI" in {
      simulate(new ComputeMemoryAxiMaster(GpuConfig(), maxOutstanding = 8, axiDataBytes = bytes)) { dut =>
        initialize(dut)
        val address = 0x1000 + bytes - 4
        val shift = (bytes - 4) * 8
        val word = BigInt("aabbccdd", 16)
        submit(dut, address, word, 15, write = true, sizeLog2 = 2, id = 5)
        dut.io.m_axi_awaddr.expect(address.U)
        dut.io.m_axi_awlen.expect(0.U)
        dut.io.m_axi_awsize.expect(2.U)
        dut.io.m_axi_wdata.expect((word << shift).U)
        dut.io.m_axi_wstrb.expect((BigInt(15) << (bytes - 4)).U)
        dut.io.m_axi_wlast.expect(true.B)
        // Independently stalled AW/W channels keep the full wide payload.
        dut.io.m_axi_awready.poke(true.B); dut.clock.step()
        dut.io.m_axi_awready.poke(false.B)
        dut.clock.step(2)
        dut.io.m_axi_wvalid.expect(true.B)
        dut.io.m_axi_wdata.expect((word << shift).U)
        dut.io.m_axi_wready.poke(true.B); dut.clock.step()
        dut.io.m_axi_wready.poke(false.B)
        dut.io.m_axi_bid.poke(5.U); dut.io.m_axi_bvalid.poke(true.B)
        dut.clock.step(); dut.io.m_axi_bvalid.poke(false.B)
        dut.io.response.valid.expect(true.B)
        dut.io.response.bits.transactionId.expect(5.U)
        dut.io.response.bits.fault.expect(false.B)
        dut.io.response.ready.poke(true.B); dut.clock.step()
        dut.io.response.ready.poke(false.B)
        submit(dut, address, 0, 0, write = false, sizeLog2 = 2, id = 3)
        dut.io.m_axi_araddr.expect(address.U)
        dut.io.m_axi_arlen.expect(0.U)
        dut.io.m_axi_arsize.expect(2.U)
        dut.io.m_axi_arready.poke(true.B); dut.clock.step()
        dut.io.m_axi_arready.poke(false.B)
        dut.io.m_axi_rid.poke(3.U); dut.io.m_axi_rdata.poke((word << shift).U)
        dut.io.m_axi_rlast.poke(true.B); dut.io.m_axi_rvalid.poke(true.B)
        dut.clock.step(); dut.io.m_axi_rvalid.poke(false.B)
        for (_ <- 0 until 3) {
          dut.io.response.valid.expect(true.B)
          dut.io.response.bits.transactionId.expect(3.U)
          dut.io.response.bits.readData.expect(word.U)
          dut.io.response.bits.fault.expect(false.B)
          dut.clock.step()
        }
      }
    }
  }

  for (bytes <- Seq(8, 32, 64)) {
    it should s"overlap read and write bursts and arbitrate simultaneous replies on ${bytes * 8}-bit AXI" in {
      simulate(new ComputeMemoryAxiMaster(GpuConfig(), maxOutstanding = 4, axiDataBytes = bytes)) { dut =>
        initialize(dut)
        val line = (BigInt(1) << 511) | BigInt("123456789abcdef", 16)
        val mask = (BigInt(1) << 64) - 1
        for (writeFirst <- Seq(true, false)) {
          val firstId = if (writeFirst) 1 else 2
          submit(dut, if (writeFirst) 0x1000 else 0x2000, line, mask, write = writeFirst, sizeLog2 = 6, id = firstId)
          // Neither AR nor AW/W is ready: accepting the opposite direction
          // must not alter the already presented address/data.
          submit(
            dut,
            if (writeFirst) 0x2000 else 0x1000,
            line,
            mask,
            write = !writeFirst,
            sizeLog2 = 6,
            id = (if (writeFirst) 2 else 1)
          )
          dut.io.m_axi_awvalid.expect(true.B)
          dut.io.m_axi_arvalid.expect(true.B)
          dut.io.m_axi_awid.expect(1.U)
          dut.io.m_axi_arid.expect(2.U)
          dut.io.m_axi_awaddr.expect(0x1000.U)
          dut.io.m_axi_araddr.expect(0x2000.U)
          dut.io.m_axi_awready.poke(true.B)
          dut.io.m_axi_arready.poke(true.B)
          dut.clock.step()
          dut.io.m_axi_awready.poke(false.B)
          dut.io.m_axi_arready.poke(false.B)
          dut.io.m_axi_wready.poke(true.B)
          for (beat <- 0 until 64 / bytes) {
            val expected = (line >> (beat * bytes * 8)) & ((BigInt(1) << (bytes * 8)) - 1)
            dut.io.m_axi_wdata.expect(expected.U)
            dut.io.m_axi_wstrb.expect(((BigInt(1) << bytes) - 1).U)
            dut.io.m_axi_wlast.expect((beat == 64 / bytes - 1).B)
            dut.clock.step()
          }
          dut.io.m_axi_wready.poke(false.B)
          // Accumulate an error from the first read beat, including when it
          // is not the last beat. Keep the write acknowledgement pending.
          dut.io.m_axi_rid.poke(2.U)
          dut.io.m_axi_rvalid.poke(true.B)
          for (beat <- 0 until 64 / bytes - 1) {
            dut.io.m_axi_rdata.poke(((line >> (beat * bytes * 8)) & ((BigInt(1) << (bytes * 8)) - 1)).U)
            dut.io.m_axi_rresp.poke((if (beat == 0) 2 else 0).U)
            dut.io.m_axi_rlast.poke(false.B)
            dut.io.m_axi_rready.expect(true.B)
            dut.clock.step()
          }
          dut.io.m_axi_rdata.poke((line >> ((64 / bytes - 1) * bytes * 8)).U)
          dut.io.m_axi_rresp.poke((if (bytes == 64) 2 else 0).U)
          dut.io.m_axi_rlast.poke(true.B)
          dut.io.m_axi_bid.poke(1.U)
          dut.io.m_axi_bresp.poke(0.U)
          dut.io.m_axi_bvalid.poke(true.B)
          val readAccepted = dut.io.m_axi_rready.peek().litToBoolean
          val writeAccepted = dut.io.m_axi_bready.peek().litToBoolean
          assert(readAccepted != writeAccepted, "simultaneous completions share one response enqueue")
          dut.clock.step()
          if (readAccepted) dut.io.m_axi_rvalid.poke(false.B)
          else dut.io.m_axi_bvalid.poke(false.B)
          if (!readAccepted) dut.io.m_axi_rready.expect(true.B)
          else dut.io.m_axi_bready.expect(true.B)
          dut.clock.step()
          dut.io.m_axi_rvalid.poke(false.B)
          dut.io.m_axi_bvalid.poke(false.B)
          val head = dut.io.response.bits.transactionId.peek().litValue
          dut.clock.step(4)
          dut.io.response.bits.transactionId.expect(head.U)
          dut.io.response.ready.poke(true.B)
          val seen = scala.collection.mutable.Set.empty[BigInt]
          for (_ <- 0 until 2) {
            dut.io.response.valid.expect(true.B)
            val id = dut.io.response.bits.transactionId.peek().litValue
            seen += id
            dut.io.response.bits.fault.expect((id == 2).B)
            dut.io.response.bits.readData.expect((if (id == 2) line else BigInt(0)).U)
            dut.clock.step()
          }
          assert(seen == Set(BigInt(1), BigInt(2)))
          dut.io.response.ready.poke(false.B)
        }
      }
    }
  }

  it should "retain the advertised outstanding credit until a queued reply is consumed" in {
    simulate(new ComputeMemoryAxiMaster(GpuConfig(), maxOutstanding = 1, axiDataBytes = 64)) { dut =>
      initialize(dut)
      submit(dut, 0x1000, 0, 0, write = false, sizeLog2 = 6, id = 0)
      dut.io.request.bits.isWrite.poke(true.B)
      dut.io.request.ready.expect(false.B)
      dut.io.m_axi_arready.poke(true.B); dut.clock.step()
      dut.io.m_axi_rvalid.poke(true.B)
      dut.io.m_axi_rlast.poke(true.B)
      dut.clock.step(); dut.io.m_axi_rvalid.poke(false.B)
      dut.clock.step(3)
      dut.io.response.valid.expect(true.B)
      dut.io.request.ready.expect(false.B)
      dut.io.response.ready.poke(true.B); dut.clock.step()
      dut.io.request.ready.expect(true.B)
    }
  }

  it should "queue pending requests by direction and count active, queued and completed transactions" in {
    simulate(new ComputeMemoryAxiMaster(GpuConfig(), maxOutstanding = 4, axiDataBytes = 64)) { dut =>
      initialize(dut)
      // One stalled AR plus two queued reads must leave admission available
      // for a write, rather than obstruct the opposite direction.
      for (id <- 0 until 3)
        submit(dut, 0x1000 + id * 64, 0, 0, write = false, sizeLog2 = 6, id = id)
      submit(dut, 0x2000, 0x55, 15, write = true, sizeLog2 = 6, id = 3)
      dut.io.request.bits.isWrite.poke(false.B)
      dut.io.request.ready.expect(false.B)
      dut.io.m_axi_arid.expect(0.U)
      dut.io.m_axi_awid.expect(3.U)
      dut.io.m_axi_arready.poke(true.B)
      dut.io.m_axi_awready.poke(true.B)
      dut.io.m_axi_wready.poke(true.B)
      dut.clock.step()
      dut.io.m_axi_arready.poke(false.B)
      dut.io.m_axi_awready.poke(false.B)
      dut.io.m_axi_wready.poke(false.B)
      dut.io.m_axi_rvalid.poke(true.B)
      dut.io.m_axi_rlast.poke(true.B)
      dut.clock.step(); dut.io.m_axi_rvalid.poke(false.B)
      dut.clock.step(3)
      dut.io.response.valid.expect(true.B)
      dut.io.response.bits.transactionId.expect(0.U)
      dut.io.m_axi_arid.expect(1.U)
      dut.io.request.ready.expect(false.B)
      // Merely completing R did not release a credit; consuming the queued
      // response does. The queued second AR remains stable throughout.
      dut.io.response.ready.poke(true.B); dut.clock.step()
      dut.io.request.ready.expect(true.B)
      dut.io.m_axi_arid.expect(1.U)
    }
  }

  it should "issue consecutive writes before B replies and retire out-of-order IDs under backpressure" in {
    simulate(new ComputeMemoryAxiMaster(GpuConfig(), maxOutstanding = 4, axiDataBytes = 64)) { dut =>
      initialize(dut)
      dut.io.m_axi_awready.poke(true.B)
      dut.io.m_axi_wready.poke(true.B)
      submit(dut, 0x1040, 0x101, 15, write = true, sizeLog2 = 6, id = 1)
      for (id <- 2 to 3) {
        dut.io.m_axi_awvalid.expect(true.B)
        dut.io.m_axi_awid.expect((id - 1).U)
        dut.io.m_axi_wvalid.expect(true.B)
        dut.io.m_axi_wdata.expect((0x100 + id - 1).U)
        dut.io.m_axi_wlast.expect(true.B)
        submit(dut, 0x1000 + id * 64, 0x100 + id, 15, write = true, sizeLog2 = 6, id = id)
      }
      dut.io.m_axi_awid.expect(3.U)
      dut.io.m_axi_wdata.expect(0x103.U)
      dut.clock.step()
      dut.io.m_axi_awvalid.expect(false.B)
      dut.io.m_axi_wvalid.expect(false.B)
      dut.io.response.valid.expect(false.B)
      // All three AW/W pairs completed before ANY acknowledgement arrived.
      for (id <- Seq(3, 1)) {
        dut.io.m_axi_bid.poke(id.U)
        dut.io.m_axi_bresp.poke((if (id == 1) 2 else 0).U)
        dut.io.m_axi_bvalid.poke(true.B)
        dut.io.m_axi_bready.expect(true.B)
        dut.clock.step()
      }
      dut.io.m_axi_bid.poke(2.U)
      dut.io.m_axi_bresp.poke(0.U)
      for (_ <- 0 until 4) {
        dut.io.m_axi_bready.expect(false.B)
        dut.io.response.valid.expect(true.B)
        dut.io.response.bits.transactionId.expect(3.U)
        dut.io.response.bits.fault.expect(false.B)
        dut.clock.step()
      }
      dut.io.response.ready.poke(true.B)
      dut.io.m_axi_bready.expect(true.B)
      dut.clock.step(); dut.io.m_axi_bvalid.poke(false.B)
      for (id <- Seq(1, 2)) {
        dut.io.response.valid.expect(true.B)
        dut.io.response.bits.transactionId.expect(id.U)
        dut.io.response.bits.fault.expect((id == 1).B)
        dut.clock.step()
      }
      dut.io.response.valid.expect(false.B)
      submit(dut, 0x2000, 0x55, 15, write = true, sizeLog2 = 6, id = 1)
      dut.io.m_axi_awid.expect(1.U)
    }
  }

  private def routedMaster =
    new ComputeMemoryAxiMaster(GpuConfig(), maxOutstanding = 16466, axiDataBytes = 32, writeIdCount = Some(60))

  it should "track every L2 write ID on a wide AXI port and retire them in reverse order" in {
    simulate(routedMaster) { dut =>
      initialize(dut)
      val io = dut.io
      io.m_axi_awready.poke(true.B)
      io.m_axi_wready.poke(true.B)
      for (id <- 0 until 60) {
        submit(dut, 0x1000 + id * 64, id, 15, write = true, sizeLog2 = 2, id = id)
        io.m_axi_awvalid.expect(true.B)
        io.m_axi_awid.expect(id.U)
        io.m_axi_wvalid.expect(true.B)
        io.m_axi_wlast.expect(true.B)
      }
      dut.clock.step()
      io.m_axi_awvalid.expect(false.B)
      io.response.ready.poke(true.B)
      io.m_axi_bvalid.poke(true.B)
      for (id <- 59 to 0 by -1) {
        io.m_axi_bid.poke(id.U)
        io.m_axi_bresp.poke((if (id == 59) 2 else 0).U)
        io.m_axi_bready.expect(true.B)
        dut.clock.step()
        io.response.valid.expect(true.B)
        io.response.bits.transactionId.expect(id.U)
        io.response.bits.fault.expect((id == 59).B)
      }
      io.m_axi_bvalid.poke(false.B)
      dut.clock.step()
      io.response.valid.expect(false.B)
      submit(dut, 0x2000, 1, 15, write = true, sizeLog2 = 2, id = 59)
      io.m_axi_awid.expect(59.U)
      // Only writes use the compact bitmap. Reads match the full tag.
      submit(dut, 0x3000, 0, 0, write = false, sizeLog2 = 2, id = 16465)
      io.m_axi_arid.expect(16465.U)
    }
  }

  it should "reject a wide BID whose low six bits alias the last completed write" in {
    val failure = intercept[chisel3.simulator.Exceptions.AssertionFailed] {
      simulate(routedMaster) { dut =>
        initialize(dut)
        dut.io.m_axi_awready.poke(true.B)
        dut.io.m_axi_wready.poke(true.B)
        submit(dut, 0x1000, 1, 15, write = true, sizeLog2 = 2, id = 59)
        dut.clock.step()
        dut.io.m_axi_bid.poke(59.U)
        dut.io.m_axi_bready.expect(true.B)
        dut.io.m_axi_bid.poke((16384 + 59).U)
        dut.io.m_axi_bvalid.poke(true.B)
        dut.io.m_axi_bready.expect(false.B)
        dut.clock.step()
      }
    }
    assert(failure.getMessage.contains("AXI write acknowledgement must follow both address and final data handshakes"))
  }

  it should "reject a write just past the last routed ID before issuing it" in {
    val failure = intercept[chisel3.simulator.Exceptions.AssertionFailed] {
      simulate(routedMaster) { dut =>
        initialize(dut)
        dut.io.request.bits.transactionId.poke(60.U)
        dut.io.request.bits.isWrite.poke(true.B)
        dut.io.request.bits.sizeLog2.poke(2.U)
        dut.io.request.valid.poke(true.B)
        dut.io.request.ready.expect(false.B)
        dut.clock.step()
      }
    }
    assert(failure.getMessage.contains("AXI write ID must fit the routed ID range"))
  }

  it should "retire an older B response while a newer burst is stalled and then transferring" in {
    simulate(new ComputeMemoryAxiMaster(GpuConfig(), maxOutstanding = 8, axiDataBytes = 8)) { dut =>
      initialize(dut)
      dut.io.m_axi_awready.poke(true.B)
      dut.io.m_axi_wready.poke(true.B)
      submit(dut, 0x1004, 0x11223344, 15, write = true, sizeLog2 = 2, id = 5)
      dut.clock.step()
      dut.io.m_axi_awready.poke(false.B)
      dut.io.m_axi_wready.poke(false.B)
      val line = (0 until 8).foldLeft(BigInt(0))((d, i) => d | (BigInt(100 + i) << (64 * i)))
      submit(dut, 0x2000, line, (BigInt(1) << 64) - 1, write = true, sizeLog2 = 6, id = 6)
      dut.io.m_axi_bid.poke(5.U)
      dut.io.m_axi_bresp.poke(2.U)
      dut.io.m_axi_bvalid.poke(true.B)
      dut.io.m_axi_bready.expect(true.B)
      dut.clock.step(); dut.io.m_axi_bvalid.poke(false.B)
      for (_ <- 0 until 3) {
        dut.io.m_axi_awvalid.expect(true.B)
        dut.io.m_axi_awid.expect(6.U)
        dut.io.m_axi_awaddr.expect(0x2000.U)
        dut.io.m_axi_wvalid.expect(true.B)
        dut.io.m_axi_wdata.expect(100.U)
        dut.clock.step()
      }
      dut.io.m_axi_awready.poke(true.B)
      dut.io.m_axi_wready.poke(true.B)
      for (beat <- 0 until 8) {
        dut.io.m_axi_wvalid.expect(true.B)
        dut.io.m_axi_wdata.expect((100 + beat).U)
        dut.io.m_axi_wlast.expect((beat == 7).B)
        dut.clock.step()
      }
      dut.io.m_axi_bid.poke(6.U)
      dut.io.m_axi_bresp.poke(0.U)
      dut.io.m_axi_bvalid.poke(true.B)
      dut.io.m_axi_bready.expect(true.B)
      dut.clock.step(); dut.io.m_axi_bvalid.poke(false.B)
      dut.io.response.ready.poke(true.B)
      dut.io.response.bits.transactionId.expect(5.U)
      dut.io.response.bits.fault.expect(true.B)
      dut.clock.step()
      dut.io.response.bits.transactionId.expect(6.U)
      dut.io.response.bits.fault.expect(false.B)
    }
  }

  it should "issue four consecutive read addresses and retire out-of-order data under backpressure" in {
    simulate(new ComputeMemoryAxiMaster(GpuConfig(), maxOutstanding = 4, axiDataBytes = 64)) { dut =>
      initialize(dut)
      dut.io.m_axi_arready.poke(true.B)
      val addresses = scala.collection.mutable.ArrayBuffer.empty[(Int, Int)]
      var cycle = 0
      def step(): Unit = {
        if (dut.io.m_axi_arvalid.peek().litToBoolean && dut.io.m_axi_arready.peek().litToBoolean)
          addresses += ((cycle, dut.io.m_axi_arid.peek().litValue.toInt))
        dut.clock.step(); cycle += 1
      }
      for (id <- 0 until 4) {
        dut.io.request.valid.poke(true.B)
        dut.io.request.bits.address.poke((0x1000 + id * 64).U)
        dut.io.request.bits.transactionId.poke(id.U)
        dut.io.request.bits.sizeLog2.poke(6.U)
        dut.io.request.ready.expect(true.B)
        step()
      }
      dut.io.request.valid.poke(false.B)
      step()
      assert(addresses.map(_._2).toSeq == Seq(0, 1, 2, 3))
      assert(addresses.map(_._1).sliding(2).forall(p => p(1) == p(0) + 1))
      dut.io.m_axi_arready.poke(false.B)
      val order = Seq(3, 1, 0, 2)
      def drive(id: Int): Unit = {
        dut.io.m_axi_rvalid.poke(true.B)
        dut.io.m_axi_rid.poke(id.U)
        dut.io.m_axi_rdata.poke((BigInt(100 + id) << 448).U)
        dut.io.m_axi_rresp.poke((if (id == 1) 2 else 0).U)
        dut.io.m_axi_rlast.poke(true.B)
      }
      for (id <- order.take(2)) {
        drive(id); dut.io.m_axi_rready.expect(true.B); step()
      }
      drive(order(2))
      for (_ <- 0 until 4) {
        dut.io.m_axi_rready.expect(false.B)
        dut.io.request.ready.expect(false.B) // Completed replies still own credits.
        step()
      }
      dut.io.response.ready.poke(true.B)
      val replies = scala.collection.mutable.ArrayBuffer.empty[Int]
      var next = 2
      var guard = 0
      while (replies.size < 4 && guard < 20) {
        if (next < 4) drive(order(next)) else dut.io.m_axi_rvalid.poke(false.B)
        if (dut.io.response.valid.peek().litToBoolean) {
          val id = dut.io.response.bits.transactionId.peek().litValue.toInt
          dut.io.response.bits.readData.expect((BigInt(100 + id) << 448).U)
          dut.io.response.bits.fault.expect((id == 1).B)
          replies += id
        }
        if (dut.io.m_axi_rvalid.peek().litToBoolean && dut.io.m_axi_rready.peek().litToBoolean) next += 1
        step(); guard += 1
      }
      assert(replies.toSeq == order)
      dut.io.request.ready.expect(true.B)
    }
  }

  it should "reassemble interleaved eight-beat read IDs with independent sticky faults" in {
    simulate(new ComputeMemoryAxiMaster(GpuConfig(), maxOutstanding = 4, axiDataBytes = 8)) { dut =>
      initialize(dut)
      dut.io.m_axi_arready.poke(true.B)
      submit(dut, 0x1000, 0, 0, write = false, sizeLog2 = 6, id = 0)
      submit(dut, 0x2000, 0, 0, write = false, sizeLog2 = 6, id = 2)
      dut.clock.step()
      dut.io.m_axi_arready.poke(false.B)
      dut.io.response.ready.poke(true.B)
      val replies = scala.collection.mutable.ArrayBuffer.empty[Int]
      def collect(): Unit = if (dut.io.response.valid.peek().litToBoolean) {
        val id = dut.io.response.bits.transactionId.peek().litValue.toInt
        val line = (0 until 8).foldLeft(BigInt(0))((d, b) => d | (BigInt(id * 100 + b + 1) << (64 * b)))
        dut.io.response.bits.readData.expect(line.U)
        dut.io.response.bits.fault.expect((id == 2).B)
        replies += id
      }
      for (beat <- 0 until 8; id <- Seq(2, 0)) {
        dut.io.m_axi_rvalid.poke(true.B)
        dut.io.m_axi_rid.poke(id.U)
        dut.io.m_axi_rdata.poke((id * 100 + beat + 1).U)
        dut.io.m_axi_rresp.poke((if (id == 2 && beat == 0) 2 else 0).U)
        dut.io.m_axi_rlast.poke((beat == 7).B)
        dut.io.m_axi_rready.expect(true.B)
        collect(); dut.clock.step()
      }
      dut.io.m_axi_rvalid.poke(false.B)
      for (_ <- 0 until 4) { collect(); dut.clock.step() }
      assert(replies.toSeq == Seq(2, 0))
    }
  }

  it should "restore distinct narrow-read lanes when responses return in reverse order" in {
    simulate(new ComputeMemoryAxiMaster(GpuConfig(), maxOutstanding = 4, axiDataBytes = 64)) { dut =>
      initialize(dut)
      dut.io.m_axi_arready.poke(true.B)
      submit(dut, 0x1004, 0, 0, write = false, sizeLog2 = 2, id = 0)
      submit(dut, 0x203c, 0, 0, write = false, sizeLog2 = 2, id = 1)
      dut.clock.step()
      dut.io.m_axi_arready.poke(false.B)
      for ((id, word, shift) <- Seq((1, 0x2222, 480), (0, 0x1111, 32))) {
        dut.io.m_axi_rvalid.poke(true.B)
        dut.io.m_axi_rid.poke(id.U)
        dut.io.m_axi_rdata.poke((BigInt(word) << shift).U)
        dut.io.m_axi_rlast.poke(true.B)
        dut.io.m_axi_rready.expect(true.B)
        dut.clock.step()
      }
      dut.io.m_axi_rvalid.poke(false.B)
      dut.io.response.ready.poke(true.B)
      for ((id, word) <- Seq((1, 0x2222), (0, 0x1111))) {
        dut.io.response.valid.expect(true.B)
        dut.io.response.bits.transactionId.expect(id.U)
        dut.io.response.bits.readData.expect(word.U)
        dut.io.response.bits.fault.expect(false.B)
        dut.clock.step()
      }
    }
  }

  it should "locate the 256-bit read saturation point with fixed native refill traffic" in {
    // Hold the two-CU master fixed and vary offered load at its private input, after the L2.
    val native = NativeBinnedGraphicsConfig.fourEngine.copy(
      writeCredits = 2,
      tileSlots = 1,
      pagedCapacity = 8,
      cusPerTextureCluster = 1
    )
    val renderer = NativeBinnedGraphicsMemoryFabric.transactions(native)
    val graphics = NativeRgba8TextureMemoryFabric.transactions(renderer, 2)
    val credits = GpuSystem.totalMemoryTransactions(2, 4, graphics)
    simulate(new ComputeMemoryAxiMaster(GpuConfig(), maxOutstanding = credits, axiDataBytes = 32)) { dut =>
      initialize(dut)
      val io = dut.io
      io.response.ready.poke(true.B)
      io.m_axi_arready.poke(true.B)
      io.request.bits.sizeLog2.poke(6.U)
      val lines = 256
      def address(i: Int): Int = 0x10000 + 64 * i
      def data(i: Int, half: Int): BigInt =
        (0 until 8).foldLeft(BigInt(0))((v, w) => (v << 32) | BigInt(address(i) + half * 32 + w * 4))
      def measure(streams: Int, period: Int, delay: Int): Int = {
        def tag(i: Int): Int =
          renderer + (i % streams) * NativeRgba8TextureMemoryFabric.clusterStride + (i / streams) % 16
        val live = scala.collection.mutable.Map.empty[Int, Int]
        val pending = scala.collection.mutable.Queue.empty[(Int, Int)]
        val beats = scala.collection.mutable.ArrayBuffer.empty[Int]
        var sent, issued, completed, cycle, stalls = 0
        while (completed < lines && cycle < 4096) {
          val offer = sent < lines && cycle >= sent / streams * period + sent % streams
          io.request.valid.poke(offer.B)
          if (offer) {
            assert(!live.contains(tag(sent)))
            io.request.bits.address.poke(address(sent).U)
            io.request.bits.transactionId.poke(tag(sent).U)
          }
          val returning = pending.headOption.exists(_._2 <= cycle)
          io.m_axi_rvalid.poke(returning.B)
          if (returning) {
            val i = pending.head._1
            val half = beats.size % 2
            io.m_axi_rid.poke(tag(i).U)
            io.m_axi_rdata.poke(data(i, half).U)
            io.m_axi_rlast.poke((half == 1).B)
            if (io.m_axi_rready.peek().litToBoolean) {
              beats += cycle
              if (half == 1) pending.dequeue()
            }
          }
          if (offer && io.request.ready.peek().litToBoolean) {
            live(tag(sent)) = sent
            sent += 1
          } else if (offer) stalls += 1
          if (io.m_axi_arvalid.peek().litToBoolean) {
            assert(issued < sent)
            io.m_axi_araddr.expect(address(issued).U)
            io.m_axi_arid.expect(tag(issued).U)
            io.m_axi_arlen.expect(1.U)
            io.m_axi_arsize.expect(5.U)
            io.m_axi_arburst.expect(1.U)
            pending.enqueue((issued, cycle + delay))
            issued += 1
          }
          if (io.response.valid.peek().litToBoolean) {
            val i = live.remove(io.response.bits.transactionId.peek().litValue.toInt).get
            io.response.bits.fault.expect(false.B)
            io.response.bits.readData.expect(((data(i, 1) << 256) | data(i, 0)).U)
            completed += 1
          }
          dut.clock.step()
          cycle += 1
        }
        assert(sent == lines && issued == lines && completed == lines && pending.isEmpty && live.isEmpty)
        assert(beats.size == 2 * lines)
        io.response.valid.expect(false.B)
        io.m_axi_arvalid.expect(false.B)
        val middle = beats.slice(64, beats.size - 64)
        val span = middle.last - middle.head + 1
        println(
          s"NATIVE_AXI_READ streams=$streams period=$period delay=$delay cycles=$cycle stalls=$stalls " +
            s"beats=${middle.size} span=$span"
        )
        span
      }
      assert(measure(1, 4, 3) == 766)
      assert(measure(2, 4, 3) == 384)
      assert(measure(1, 2, 3) == 384)
      assert(measure(2, 2, 3) == 384)
      assert(measure(2, 2, 15) > 384)
    }
  }

}
