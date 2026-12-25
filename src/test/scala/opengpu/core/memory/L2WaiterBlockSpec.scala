package opengpu.core.memory

import chisel3._
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec

class L2WaiterBlockSpec extends AnyFlatSpec {
  behavior of "L2WaiterSet"

  private def exercise(capacity: Int): Unit = {
    simulate(new L2WaiterSet(capacity)) { dut =>
      val port = dut.io
      var pending = Set.empty[Int]
      def cycle(add: Option[Int] = None, remove: Option[Int] = None): Unit = {
        port.allocate.poke(add.isDefined.B)
        port.allocationId.poke(add.getOrElse(0).U)
        port.retire.poke(remove.isDefined.B)
        port.retirementId.poke(remove.getOrElse(0).U)
        if (pending.nonEmpty) port.first.expect(pending.min.U)
        val probes = Seq(0, 1, 81, 255, 256, 257, 511, 512, capacity - 1, capacity) ++ add.toSeq ++ remove.toSeq
        for (id <- probes.distinct) {
          port.lookup.poke(id.U)
          port.contains.expect(pending(id).B)
        }
        pending ++= add.filter(_ < capacity)
        pending --= remove
        port.nextPresent.expect(pending.nonEmpty.B)
        dut.clock.step()
      }

      dut.reset.poke(true.B)
      dut.clock.step()
      dut.reset.poke(false.B)
      val last = capacity - 1
      cycle(Some(last))
      if (capacity > 1024) {
        cycle(Some(last - 1024))
        cycle(Some(1024), Some(last - 1024))
      }
      for (id <- Seq(511, 256, 255, 0, 257, 1)) cycle(Some(id))
      cycle(Some(512), Some(0))
      cycle(Some(255), Some(255))
      cycle(Some(0), Some(last))
      cycle(Some(capacity)) // The unused part of the final block must not alias a valid ID.
      cycle(remove = Some(capacity))
      while (pending.nonEmpty) cycle(remove = Some(pending.min))
      cycle()
      cycle(Some(0))
      cycle(Some(256))
      cycle(Some(last), Some(0))
      cycle(remove = Some(256))
      cycle(remove = Some(last))
      cycle()
    }
  }

  it should "preserve priority and membership across full blocks and an 82-bit tail" in {
    exercise(594)
  }

  it should "keep a one-bit tail independent of both lower blocks" in {
    exercise(513)
  }

  it should "distinguish transactions sharing the low ten ID bits" in {
    exercise(1106)
  }
}
