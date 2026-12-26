package opengpu.core.memory

import chisel3._
import opengpu.config.{CachePolicy, GpuConfig}
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec

class L2RegularResponseSpec extends AnyFlatSpec {
  private def slice(ids: Int) =
    new SharedL2Slice(GpuConfig(lanes = 4), sets = 8, ways = 2, maxOutstanding = ids, transactionsPerCu = 2)

  private def initialize(d: SharedL2Slice): Unit = {
    d.io.request.valid.poke(false.B)
    d.io.request.bits.poke(0.U.asTypeOf(d.io.request.bits))
    d.io.request.bits.sizeLog2.poke(6.U)
    d.io.request.bits.address.poke(0x1000.U)
    d.io.response.ready.poke(false.B)
    d.io.memoryRequest.ready.poke(true.B)
    d.io.memoryResponse.valid.poke(false.B)
    d.io.memoryResponse.bits.poke(0.U.asTypeOf(d.io.memoryResponse.bits))
    d.io.clearPerformanceCounters.poke(false.B)
    d.io.invalidate.foreach(_.ready.poke(true.B))
    d.io.invalidateDone.foreach(_.valid.poke(false.B))
    d.io.atomicRequest.foreach(_.valid.poke(false.B))
    d.io.atomicResponse.foreach(_.ready.poke(true.B))
    d.io.hostInvalidate.valid.poke(false.B)
    d.io.hostInvalidateDone.ready.poke(true.B)
    d.reset.poke(true.B)
    d.clock.step()
    d.reset.poke(false.B)
  }

  private def request(d: SharedL2Slice, id: Int): Unit = {
    d.io.request.bits.transactionId.poke(id.U)
    d.io.request.valid.poke(true.B)
    d.io.request.ready.expect(true.B)
    d.clock.step()
    d.io.request.valid.poke(false.B)
  }

  private def retire(d: SharedL2Slice, id: Int, data: Int, fault: Boolean = false): Unit = {
    for (_ <- 0 until 3) {
      d.io.response.valid.expect(true.B)
      d.io.response.bits.transactionId.expect(id.U)
      d.io.response.bits.readData.expect(data.U)
      d.io.response.bits.fault.expect(fault.B)
      d.io.memoryRequest.valid.expect(false.B)
      d.io.drained.expect(false.B)
      d.clock.step()
    }
    d.io.response.ready.poke(true.B)
    d.clock.step()
    d.io.response.ready.poke(false.B)
  }

  it should "merge blocking bypass IDs through the lower reply when no dedicated ID fits" in {
    simulate(slice(7)) { d =>
      initialize(d)
      d.io.request.bits.cachePolicy.poke(CachePolicy.uncached)
      request(d, 6)
      d.io.memoryRequest.valid.expect(true.B)
      d.io.memoryRequest.bits.transactionId.expect(6.U)
      request(d, 3)
      d.io.request.ready.expect(false.B) // duplicate
      d.io.request.bits.transactionId.poke(0.U)
      d.io.request.bits.cachePolicy.poke(CachePolicy.cached)
      d.io.request.ready.expect(false.B)
      d.io.request.bits.cachePolicy.poke(CachePolicy.uncached)
      d.io.memoryResponse.valid.poke(true.B)
      d.io.memoryResponse.bits.transactionId.poke(6.U)
      d.io.memoryResponse.bits.readData.poke(0x42.U)
      d.io.memoryResponse.bits.fault.poke(true.B)
      d.io.memoryResponse.ready.expect(true.B)
      request(d, 0) // same edge as the lower response
      d.io.memoryResponse.valid.poke(false.B)
      for (id <- Seq(0, 3, 6)) retire(d, id, 0x42, fault = true)
      d.io.response.valid.expect(false.B)
      d.io.drained.expect(true.B)

      // Reuse the first ID. A successful bypass must not install the line.
      request(d, 0)
      d.io.memoryRequest.valid.expect(true.B)
      d.clock.step()
      d.io.memoryResponse.bits.fault.poke(false.B)
      d.io.memoryResponse.valid.poke(true.B)
      d.io.memoryResponse.ready.expect(true.B)
      d.clock.step()
      d.io.memoryResponse.valid.poke(false.B)
      retire(d, 0, 0x42)
      d.io.request.bits.cachePolicy.poke(CachePolicy.cached)
      request(d, 6)
      for (_ <- 0 until 16 if !d.io.memoryRequest.valid.peek().litToBoolean) d.clock.step()
      d.io.memoryRequest.valid.expect(true.B)
      assert(d.io.memoryRequest.bits.transactionId.peek().litValue < 4)
    }
  }

  for (ids <- Seq(8, 97)) {
    it should s"preserve a stalled hit ID with an independent bypass outstanding at capacity $ids" in {
      simulate(slice(ids)) { d =>
        initialize(d)
        request(d, 1)
        def await(signal: Bool): Unit = {
          for (_ <- 0 until 16 if !signal.peek().litToBoolean) d.clock.step()
          signal.expect(true.B)
        }
        await(d.io.memoryRequest.valid)
        val miss = d.io.memoryRequest.bits.transactionId.peek().litValue
        d.clock.step()
        def reply(lower: BigInt, data: Int): Unit = {
          d.io.memoryResponse.bits.transactionId.poke(lower.U)
          d.io.memoryResponse.bits.readData.poke(data.U)
          d.io.memoryResponse.valid.poke(true.B)
          d.io.memoryResponse.ready.expect(true.B)
          d.clock.step()
          d.io.memoryResponse.valid.poke(false.B)
        }
        reply(miss, 0x12)
        await(d.io.response.valid)
        retire(d, 1, 0x12)
        d.io.request.bits.cachePolicy.poke(CachePolicy.uncached)
        request(d, 2)
        d.io.memoryRequest.valid.expect(true.B)
        d.io.memoryRequest.bits.transactionId.expect(7.U)
        d.io.request.bits.cachePolicy.poke(CachePolicy.cached)
        request(d, ids - 1)
        d.io.request.bits.transactionId.poke(0.U)
        d.clock.step()
        retire(d, ids - 1, 0x12)
        d.io.drained.expect(false.B)
        reply(7, 0x34)
        retire(d, 2, 0x34)
        d.io.response.valid.expect(false.B)
        d.io.drained.expect(true.B)
        d.io.performance.loadHits.expect(1.U)
      }
    }
  }

  it should "keep the large requester bitmap out of the slice while retaining all four miss waiter sets" in {
    val rtl = circt.stage.ChiselStage.emitCHIRRTL(slice(16466))
    assert(!rtl.contains("UInt<16466>"))
    assert(" of L2WaiterSet".r.findAllIn(rtl).length == 4)
    assert(" of L2WaiterBlock".r.findAllIn(rtl).length == 65)
    assert(rtl.contains("UInt<82>")) // 64 full 256-ID blocks and the tail
  }
}
