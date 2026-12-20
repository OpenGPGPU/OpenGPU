package opengpu.system

import chisel3._
import chisel3.reflect.DataMirror
import opengpu.core.memory.{StorageDescriptorLayout, StorageDescriptorTable}
import opengpu.graphics.GraphicsStage
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec
import scala.collection.mutable

class GpuSystemFragmentBuffersSpec extends AnyFlatSpec {
  private def zero(data: Data): Unit = data match {
    case r: Record                                                     => r.elements.values.foreach(zero)
    case v: Vec[_]                                                     => v.foreach(zero)
    case b: Bool if DataMirror.directionOf(b) == ActualDirection.Input => b.poke(false.B)
    case u: UInt if DataMirror.directionOf(u) == ActualDirection.Input => u.poke(0.U)
    case s: SInt if DataMirror.directionOf(s) == ActualDirection.Input => s.poke(0.S)
    case _                                                             => ()
  }

  it should "retain two routed fragment publications and deny unrelated shader tasks on the same CUs" in {
    val linkedWords = sys.props.get("opengpu.linkedFragmentBufferWords")
    simulate(new GraphicsImageRouterSystemHarness(buffers = true, fullCapacity = linkedWords.isDefined)) { d =>
      val gpu = d.io.system
      zero(d.io)
      d.io.blockLaunch.poke(true.B)
      d.reset.poke(true.B)
      d.clock.step(2)
      d.reset.poke(false.B)
      gpu.graphicsDrained.poke(true.B)
      gpu.graphicsShaderL1Invalidate.ready.poke(true.B)
      gpu.trap.foreach(_.ready.poke(true.B))
      d.io.clients.foreach(_.trap.ready.poke(true.B))

      val memory = mutable.Map.empty[BigInt, Int]
      def put(a: BigInt, v: BigInt): Unit =
        for (i <- 0 until 4) memory(a + i) = ((v >> (8 * i)) & 255).toInt
      def get(a: BigInt, n: Int): BigInt =
        (0 until n).map(i => BigInt(memory.getOrElse(a + i, 0xa5)) << (8 * i)).sum
      def word(fn: Int, rd: Int, vs1: Int, vs2: Int = 0, form: Int = 0, opcode: Int = 0x2b): BigInt =
        (BigInt(fn) << 26) | (BigInt(1) << 25) | (BigInt(vs2) << 20) | (BigInt(vs1) << 15) |
          (BigInt(form) << 12) | (BigInt(rd) << 7) | opcode
      def splat(rd: Int, value: Int): BigInt = word(23, rd, value, form = 3, opcode = 0x57)
      val start = Vector(BigInt("0104f057", 16), splat(2, 0), splat(3, 3))
      val increment = word(18, 12, 3)
      val end = BigInt("30500073", 16)
      // Store three, load it, add three at byte 72 and increment counter three.
      val program = start ++ Vector(
        splat(4, 4),
        word(14, 0, 3),
        word(16, 0, 2, 4),
        word(15, 10, 2, 4),
        BigInt("04800193", 16),
        word(23, 5, 3, form = 4, opcode = 0x57),
        word(24, 0, 3, 2),
        word(25, 11, 2, 5, form = 1),
        increment,
        end
      )
      program.zipWithIndex.foreach { case (v, i) => put(0x1000 + i * 4, v) }
      (start ++ Vector(increment, end)).zipWithIndex.foreach { case (v, i) => put(0x2000 + i * 4, v) }

      def tableBase(client: Int): Int = 0x8000 + client * 0x4000
      def dataBase(client: Int): Int = tableBase(client) + 0x1000
      def counterBase(client: Int): Int = tableBase(client) + 0x2000
      def initial(client: Int): Int = 100 + client * 100
      def payload(client: Int): Int = 0x20000 + client * 0x10000
      def descriptor(
          address: Int,
          base: Int,
          size: Int,
          generation: Int,
          binding: Int = 0,
          writable: Boolean = true
      ): Unit = {
        val words = Seq[BigInt](
          StorageDescriptorLayout.magic,
          64,
          1,
          7,
          11,
          generation,
          binding,
          1,
          1,
          if (writable) 1 else 0,
          base,
          base + size,
          0,
          base,
          base + ((size + 63) & ~63),
          0
        )
        words.zipWithIndex.foreach { case (v, i) => put(address + i * 4, v) }
      }
      for (client <- 0 until 2) {
        descriptor(tableBase(client), dataBase(client), 128, 13 + client)
        descriptor(tableBase(client) + 256, counterBase(client), 32, 13 + client)
        put(dataBase(client) + 72, initial(client))
        put(counterBase(client) + 12, initial(client) + 50)
      }

      case class Reply(id: BigInt, address: BigInt, data: BigInt, mask: BigInt, write: Boolean, due: Int)
      val pending = mutable.Queue.empty[Reply]
      val results = Map(
        10 -> mutable.ArrayBuffer.empty[BigInt],
        11 -> mutable.ArrayBuffer.empty[BigInt],
        12 -> mutable.ArrayBuffer.empty[BigInt]
      )
      var cycle, writes, traps = 0
      var both, allowTrap = false
      val dataRequests = Array(0, 0)
      def shortData(client: Int): Int = dataBase(client) + 0x800
      def shortCounter(client: Int): Int = counterBase(client) + 0x800
      def tick(): Unit = {
        both ||= gpu.busyComputeUnits.peek().litValue == 3
        gpu.trap.foreach(_.valid.expect(false.B))
        for (i <- 0 until 2) {
          val wb = gpu.committedVectorWriteback(i)
          if (wb.valid.peek().litToBoolean) results.get(wb.bits.vd.peek().litValue.toInt).foreach { values =>
            for (lane <- 0 until 4) values += wb.bits.data(lane).peek().litValue
          }
          val trap = d.io.clients(i).trap
          if (trap.valid.peek().litToBoolean) {
            val event = trap.bits.event
            assert(
              allowTrap && i == 0,
              s"client=$i pc=${event.pc.peek().litValue.toString(16)} cause=${event.cause.peek().litValue}"
            )
            trap.bits.taskId.expect(3.U)
            traps += 1
          }
        }
        gpu.memoryRequest.ready.poke((cycle % 5 != 0).B)
        val reply = pending.headOption.filter(_.due <= cycle)
        gpu.memoryResponse.valid.poke(reply.nonEmpty.B)
        reply.foreach { r =>
          gpu.memoryResponse.bits.transactionId.poke(r.id.U)
          gpu.memoryResponse.bits.readData.poke(r.data.U)
        }
        if (reply.nonEmpty && gpu.memoryResponse.ready.peek().litToBoolean) {
          val r = pending.dequeue()
          if (r.write)
            for (i <- 0 until 64 if r.mask.testBit(i))
              memory(r.address + i) = ((r.data >> (8 * i)) & 255).toInt
        }
        if (gpu.memoryRequest.valid.peek().litToBoolean && gpu.memoryRequest.ready.peek().litToBoolean) {
          val q = gpu.memoryRequest.bits
          val a = q.address.peek().litValue
          val write = q.isWrite.peek().litToBoolean
          for (client <- 0 until 2) {
            if (
              (a >= shortData(client) && a < shortData(client) + 128) ||
              (a >= shortCounter(client) && a < shortCounter(client) + 64)
            )
              dataRequests(client) += 1
          }
          if (write) writes += 1
          pending.enqueue(
            Reply(
              q.transactionId.peek().litValue,
              a,
              if (write) q.writeData.peek().litValue else get(a, 64),
              q.byteMask.peek().litValue,
              write,
              cycle + (if (write) 17 else 3)
            )
          )
        }
        d.clock.step()
        cycle += 1
      }
      def until(label: String)(condition: => Boolean): Unit = {
        val limit = cycle + 30000
        while (!condition && cycle < limit) tick()
        assert(condition, s"$label stalled at $cycle")
      }
      def leases(active: Boolean): Unit = {
        gpu.storageLease.get.expect(active.B)
        gpu.atomicCounterLease.get.expect(active.B)
      }
      def submit(
          client: Int,
          stage: Int = GraphicsStage.fragment,
          counterOnly: Boolean = false,
          stale: Boolean = false,
          mismatch: Boolean = false,
          disable: Boolean = false,
          mismatchedImage: Boolean = false,
          helpers: Int = 0,
          linked: Boolean = false,
          forged: Boolean = false,
          shortViews: Boolean = false,
          bounded: Boolean = false
      ): Unit = {
        val port = d.io.clients(client)
        port.imageTask.get.stage.poke(stage.U)
        val image = port.imageTask.get
        image.enabled.poke(mismatchedImage.B)
        image.table.version.poke(1.U)
        image.table.base.poke(0x7000.U)
        image.table.limit.poke(0x7100.U)
        image.table.identity.context.poke(7.U)
        image.table.identity.pass.poke(11.U)
        image.table.identity.generation.poke(19.U)
        val tasks = port.fragmentBuffers.get
        def bind(t: StorageDescriptorTable, offset: Int, bytes: Int, generation: Int): Unit = {
          val location =
            if (shortViews && linked) 0xa00
            else if (shortViews) 0xc00
            else if (forged) 0x800
            else if (linked) 0x400
            else 0
          val address = tableBase(client) + offset + location
          t.version.poke((if (bounded) 2 else 1).U)
          t.base.poke(address.U)
          t.limit.poke((address + bytes).U)
          t.identity.context.poke(7.U)
          t.identity.pass.poke(11.U)
          t.identity.generation.poke(generation.U)
        }
        tasks.storage.enabled.poke((!counterOnly && !disable).B)
        tasks.counter.enabled.poke((!disable).B)
        val generation =
          if (stale) 17
          else if (shortViews && linked) 53 + client
          else if (shortViews) 43 + client
          else if (forged) 33
          else if (linked) 23 + client
          else 13 + client
        bind(tasks.storage.table, 0, 256, generation)
        bind(tasks.counter.table, 256, 64, if (mismatch) 19 else generation)
        port.launch.bits.commandId.poke(3.U)
        val q = port.launch.bits.launch
        q.invocations.helpers.poke(helpers.U)
        q.kernelPc.poke((if (linked) 0x3000 else if (counterOnly) 0x2000 else 0x1000).U)
        q.kernargAddress.poke((if (linked) payload(client) else 0).U)
        for (i <- 0 until 3) {
          q.gridSize(i).poke(1.U)
          q.localSize(i).poke((if (i == 0) 4 else 1).U)
        }
        port.launch.valid.poke(true.B)
        until("router admission")(port.launch.ready.peek().litToBoolean)
        tick()
        port.launch.valid.poke(false.B)
        // Only the captured publication may reach the CU.
        port.imageTask.get.stage.poke(GraphicsStage.vertex.U)
        zero(tasks)
        leases(true)
      }
      def retire(success: Boolean): Int = {
        until("completion")(d.io.clients.exists(_.completion.valid.peek().litToBoolean))
        val client = d.io.clients.indexWhere(_.completion.valid.peek().litToBoolean)
        val port = d.io.clients(client).completion
        for (_ <- 0 until 5) {
          port.valid.expect(true.B)
          port.bits.commandId.expect(3.U)
          port.bits.success.expect(success.B)
          leases(true)
          tick()
        }
        port.ready.poke(true.B)
        tick()
        port.ready.poke(false.B)
        client
      }
      def drain(): Unit = {
        until("drain")(pending.isEmpty && gpu.vmContextIdle.peek().litToBoolean)
        leases(false)
      }
      leases(false)
      submit(0)
      submit(1)
      for (_ <- 0 until 5) {
        leases(true)
        gpu.busyComputeUnits.expect(0.U)
        tick()
      }
      d.io.blockLaunch.poke(false.B)
      val first = retire(success = true)
      leases(true)
      assert(retire(success = true) != first)
      drain()
      assert(both)
      assert(results(10).toVector == Vector.fill(8)(BigInt(3)))
      assert(results(11).sorted == Seq(100, 103, 106, 109, 200, 203, 206, 209))
      assert(results(12).sorted == Seq(150, 151, 152, 153, 250, 251, 252, 253))
      for (i <- 0 until 2) {
        val guards = BigInt("a5" * 64, 16)
        def replace(offset: Int, value: Int): BigInt = {
          val shift = offset * 8
          (guards & ~(BigInt("ffffffff", 16) << shift)) | (BigInt(value) << shift)
        }
        assert(get(dataBase(i), 64) == replace(4, 3))
        assert(get(dataBase(i) + 64, 64) == replace(8, initial(i) + 12))
        assert(get(counterBase(i), 64) == replace(12, initial(i) + 54))
      }

      allowTrap = true
      def denied(launch: => Unit): Unit = {
        val before = writes
        val faults = traps
        launch
        assert(retire(success = false) == 0)
        drain()
        assert(traps > faults && writes == before)
      }
      denied(submit(0, stage = GraphicsStage.vertex))
      denied(submit(0, stage = GraphicsStage.compute, counterOnly = true))
      denied(submit(0, mismatch = true))
      denied(submit(0, stale = true))
      denied(submit(0, mismatchedImage = true))
      denied(submit(0, counterOnly = true, disable = true))
      allowTrap = false
      submit(0, counterOnly = true)
      assert(retire(success = true) == 0)
      drain()
      assert(get(counterBase(0) + 12, 4) == 158)
      assert(get(counterBase(1) + 12, 4) == 254)

      // Two real lanes update the atomics. A subsequent helper-only group
      // still reads storage but must not issue stores or change either word.
      for (mask <- Seq(10, 15)) {
        val previous = writes
        val reads = results(10).size
        submit(0, helpers = mask)
        assert(retire(success = true) == 0)
        drain()
        assert(results(10).drop(reads).toVector == Vector.fill(4)(BigInt(3)))
        assert(get(dataBase(0) + 72, 4) == 118)
        assert(get(counterBase(0) + 12, 4) == 160)
        if (mask == 15) assert(writes == previous)
      }
      // Keep one client's last legal operations concurrent with the other
      // client's first out-of-range store, load, atomic add and increment.
      for (i <- 0 until 2) {
        val base = tableBase(i) + 0xc00
        descriptor(base, shortData(i), if (i == 0) 4 else 76, 43 + i)
        descriptor(base + 256, shortCounter(i), if (i == 0) 12 else 16, 43 + i)
      }
      put(shortData(1) + 72, 400)
      put(shortCounter(1) + 12, 500)
      results.values.foreach(_.clear())
      both = false
      d.io.blockLaunch.poke(true.B)
      submit(0, shortViews = true, bounded = true)
      submit(1, shortViews = true)
      d.io.blockLaunch.poke(false.B)
      val firstShort = retire(success = true)
      assert(retire(success = true) != firstShort)
      drain()
      assert(both && dataRequests(0) == 0 && dataRequests(1) > 0)
      for ((rd, legal) <- Seq(10 -> Seq.fill(4)(3), 11 -> Seq(400, 403, 406, 409), 12 -> Seq(500, 501, 502, 503)))
        assert(results(rd).sorted == Seq.fill(4)(0) ++ legal)
      assert(get(shortData(0), 128) == BigInt("a5" * 128, 16))
      assert(get(shortCounter(0), 64) == BigInt("a5" * 64, 16))
      assert(get(shortData(1) + 4, 4) == 3 && get(shortData(1) + 72, 4) == 412)
      assert(get(shortCounter(1) + 12, 4) == 504)
      // Reuse the same descriptors under strict policy. A bounded table
      // doesn't authorize a stale generation or change later strict tasks.
      allowTrap = true
      denied(submit(0, shortViews = true))
      denied(submit(0, shortViews = true, counterOnly = true))
      denied(submit(0, shortViews = true, bounded = true, stale = true))
      allowTrap = false
      submit(0, shortViews = true, bounded = true)
      assert(retire(success = true) == 0)
      drain()
      assert(dataRequests(0) == 0)
      info("Concurrent bounded and strict fragment storage and counters passed with no out-of-range data requests")

      // Optional Mesa-linked ABI4 shader. Keep its original instructions,
      // including all four color channels and the epilogue control array.
      linkedWords.foreach { path =>
        val words = java.nio.file.Files.readAllLines(java.nio.file.Paths.get(path))
        require(words.size > 0 && words.size <= 512)
        for (i <- 0 until words.size) {
          require(words.get(i).matches("[0-9a-f]{8}"))
          put(0x3000 + i * 4, BigInt(words.get(i), 16))
        }
        def src(i: Int): Int = tableBase(i) + 0x3000
        def dst(i: Int): Int = src(i) + 256
        def counter(i: Int): Int = src(i) + 512
        def addend(i: Int): Int = i + 3
        for (i <- 0 until 2) {
          val base = tableBase(i) + 0x400
          descriptor(base, src(i), 4, 23 + i, writable = false)
          descriptor(base + 64, dst(i), 20, 23 + i, binding = 1)
          descriptor(base + 256, counter(i), 32, 23 + i)
          put(src(i), addend(i))
          put(dst(i), initial(i))
          put(counter(i) + 12, 0)
        }
        // Test a distinct, immutable publication with the wrong binding identity.
        val badTable = tableBase(0) + 0x800
        descriptor(badTable, src(0), 4, 33, writable = false)
        descriptor(badTable + 64, dst(0), 20, 33, binding = 0)
        descriptor(badTable + 256, counter(0), 32, 33)
        allowTrap = true
        denied(submit(0, linked = true, forged = true))
        allowTrap = false
        both = false
        d.io.blockLaunch.poke(true.B)
        submit(0, linked = true)
        submit(1, linked = true)
        d.io.blockLaunch.poke(false.B)
        val firstLinked = retire(success = true)
        assert(retire(success = true) != firstLinked)
        drain()
        assert(both)
        for (i <- 0 until 2) {
          val guards = BigInt("a5" * 60, 16)
          assert(get(src(i), 4) == addend(i) && get(src(i) + 4, 60) == guards)
          assert(get(dst(i), 4) == initial(i) + 4 * addend(i))
          assert(get(dst(i) + 20, 44) == BigInt("a5" * 44, 16))
          assert(get(counter(i), 12) == BigInt("a5" * 12, 16))
          assert(get(counter(i) + 12, 4) == 4 && get(counter(i) + 16, 48) == BigInt("a5" * 48, 16))
          def result(array: Int, lane: Int): BigInt = get(payload(i) + 4 * (array * 128 + lane), 4)
          val lanes = 0 until 4
          assert(lanes.map(result(73, _)).sorted == lanes.map(l => initial(i) + l * addend(i)))
          assert(lanes.map(result(74, _)).sorted == lanes)
          for (lane <- lanes) {
            val index = result(74, lane).toInt
            assert(result(72, lane) == addend(i) && result(75, lane) == 1 && result(89, lane) == 5)
            assert(get(dst(i) + 4 + index * 4, 4) == result(73, lane))
          }
          for (array <- Seq(72, 73, 74, 75, 89))
            assert(get(payload(i) + array * 512 + 16, 496) == BigInt("a5" * 496, 16))
        }
        // Keep only two old-value slots visible. The other two invocations
        // still perform both legal atomics and publish their fragment colors.
        val shortTable = tableBase(0) + 0xa00
        val input = src(0) + 0x400
        val output = dst(0) + 0x400
        val count = counter(0) + 0x400
        descriptor(shortTable, input, 4, 53, writable = false)
        descriptor(shortTable + 64, output, 12, 53, binding = 1)
        descriptor(shortTable + 256, count, 16, 53)
        put(input, 7)
        put(output, 1000)
        put(count + 12, 0)
        submit(0, linked = true, shortViews = true, bounded = true)
        assert(retire(success = true) == 0)
        drain()
        assert(get(output, 4) == 1028 && get(count + 12, 4) == 4)
        assert(get(output + 12, 52) == BigInt("a5" * 52, 16))
        def color(array: Int, lane: Int): BigInt = get(payload(0) + 4 * (array * 128 + lane), 4)
        val lanes = 0 until 4
        assert(lanes.map(color(73, _)).sorted == lanes.map(l => 1000 + l * 7))
        assert(lanes.map(color(74, _)).sorted == lanes)
        for (lane <- lanes) {
          val index = color(74, lane).toInt
          assert(color(72, lane) == 7 && color(75, lane) == 1 && color(89, lane) == 5)
          if (index < 2) assert(get(output + 4 + index * 4, 4) == color(73, lane))
        }
        info(
          s"Linked fragment buffer execution passed on both CUs with ${words.size} words and a truncated output view"
        )
      }
    }
  }
}
