package opengpu.graphics

import chisel3._
import chisel3.util._
import chisel3.reflect.DataMirror
import opengpu.config.GpuConfig
import opengpu.core.memory._
import opengpu.dispatch.{KernelCommand, KernelCommandResult, KernelCommandStatus}
import opengpu.graphics.tessellation._
import opengpu.system._
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec
import scala.collection.mutable

/** Sliced VS instruction fixture with physical CUs and a patch SRAM. */
private class TessellationVertexPatchSourceHarness(checkedTextures: Boolean) extends Module {
  val config = GpuConfig(lanes = 16, warps = 8, l2Sets = 8, l2Ways = 2)
  val p = VertexShaderStageConfig(VertexInputFetchConfig(1, 1), 1)
  private val slots = GpuSystem.totalMemoryTransactions(2, 4, 4)
  val io = IO(new Bundle {
    val task = Flipped(Decoupled(new TessellationVertexPatchTask(p)))
    val stageTextures = Option.when(checkedTextures)(Input(new SixStageTextureStageResources))
    val completion = Decoupled(new TessellationVertexPatchCompletion)
    val inspect = Flipped(Decoupled(new TessellationPatchAccess))
    val inspected = Decoupled(new TessellationPatchReply)
    val end = Flipped(Decoupled(Bool()))
    val memoryRequest = Decoupled(new ComputeMemoryRequest(config, 64, slots))
    val memoryResponse = Flipped(Decoupled(new ComputeMemoryResponse(64, slots)))
    val cancel = Input(Bool()); val sealedInput = Output(Bool()); val patchBusy = Output(Bool())
    val holdInputReply = Input(Bool()); val rejectInputComponent = Input(Bool())
    val heldInputReply = Output(Valid(new TessellationPatchReply))
    val sourceBusy = Output(Bool()); val launched = Output(Bool())
    val compute = Flipped(Decoupled(new KernelCommand(config, 8)))
    val computeCompletion = Decoupled(new KernelCommandResult(8))
    val computeActive = Output(Bool())
    val computeTrap = Output(Bool())
    val graphicsOwned = Output(UInt(2.W))
  })
  private val source = Module(
    new TessellationVertexPatchSource(config, p, SharedCuShaderConfig(2), checkedTextures = checkedTextures)
  )
  private val store = Module(new TessellationPatchStore(zeroOnBegin = true))
  private val system = Module(
    new GpuSystem(
      config,
      numComputeUnits = 2,
      enableGraphicsKernels = true,
      graphicsHostTransactions = 4,
      instructionCacheSets = 4,
      instructionCacheWays = 1,
      vectorCacheSets = 4,
      vectorCacheWays = 1
    )
  )
  private def tie(data: Data): Unit = data match {
    case r: Record                                                     => r.elements.values.foreach(tie)
    case v: Vec[_]                                                     => v.foreach(tie)
    case b: Bool if DataMirror.directionOf(b) == ActualDirection.Input => b := false.B
    case s: SInt if DataMirror.directionOf(s) == ActualDirection.Input => s := 0.S
    case u: UInt if DataMirror.directionOf(u) == ActualDirection.Input => u := 0.U
    case _                                                             => ()
  }
  tie(system.io)
  system.io.graphicsKernels.get <> source.io.shared
  system.io.graphicsHostRequest <> source.io.memoryRequest
  source.io.memoryResponse <> system.io.graphicsHostResponse
  system.io.command <> io.compute
  io.computeCompletion <> system.io.commandCompletion
  io.computeActive := system.io.activeWarps(0).orR
  io.computeTrap := system.io.trap.map(_.valid).reduce(_ || _)
  io.graphicsOwned := system.io.graphicsKernels.get.owned
  system.io.graphicsDrained := !source.io.busy
  system.io.graphicsShaderL1Invalidate.ready := true.B
  io.memoryRequest <> system.io.memoryRequest; system.io.memoryResponse <> io.memoryResponse
  source.io.cancel := io.cancel
  io.sourceBusy := source.io.busy; io.launched := source.io.shared.launch.fire

  private object State extends ChiselEnum { val idle, opening, start, running, inspect = Value }
  private val state = RegInit(State.idle)
  private val task = Reg(new TessellationVertexPatchTask(p))
  private val sealedInput = RegInit(false.B)
  private val inspectionReply = RegInit(false.B)
  store.io.begin.valid := state === State.idle && io.task.valid
  store.io.begin.bits := io.task.bits.layout
  io.task.ready := state === State.idle && store.io.begin.ready
  store.io.beginResult.ready := state === State.opening
  source.io.task.valid := state === State.start; source.io.task.bits := task
  io.stageTextures.foreach(stage => source.io.stageTextures.get := RegEnable(stage, io.task.fire))
  io.completion.valid := state === State.running && source.io.completion.valid
  io.completion.bits := source.io.completion.bits
  source.io.completion.ready := state === State.running && io.completion.ready

  store.io.access.valid := Mux(state === State.inspect, io.inspect.valid, source.io.load.valid)
  store.io.access.bits := Mux(state === State.inspect, io.inspect.bits, source.io.load.bits)
  when(state === State.running && io.rejectInputComponent) { store.io.access.bits.component := 64.U }
  source.io.load.ready := state === State.running && store.io.access.ready
  io.inspect.ready := state === State.inspect && store.io.access.ready
  when(store.io.access.fire) { inspectionReply := state === State.inspect }
  val blockInputReply = io.holdInputReply && !inspectionReply
  io.heldInputReply.valid := store.io.reply.valid && blockInputReply
  io.heldInputReply.bits := store.io.reply.bits
  source.io.reply.valid := store.io.reply.valid && !inspectionReply && !blockInputReply
  source.io.reply.bits := 0.U.asTypeOf(source.io.reply.bits)
  source.io.reply.bits.result := store.io.reply.bits
  io.inspected.valid := store.io.reply.valid && inspectionReply
  io.inspected.bits := store.io.reply.bits
  store.io.reply.ready := Mux(inspectionReply, io.inspected.ready, source.io.reply.ready && !blockInputReply)
  source.io.seal.ready := state === State.running && store.io.access.ready && !source.io.load.valid
  when(source.io.seal.fire) { sealedInput := true.B }
  io.sealedInput := sealedInput; io.patchBusy := store.io.busy
  store.io.end.valid := state === State.inspect && io.end.valid
  store.io.end.bits := io.end.bits
  io.end.ready := state === State.inspect && store.io.end.ready
  switch(state) {
    is(State.idle) { when(io.task.fire) { task := io.task.bits; sealedInput := false.B; state := State.opening } }
    is(State.opening) {
      when(store.io.beginResult.fire) { assert(store.io.beginResult.bits === 0.U); state := State.start }
    }
    is(State.start) { when(source.io.task.fire) { state := State.running } }
    is(State.running) { when(io.completion.fire) { state := State.inspect } }
    is(State.inspect) { when(io.end.fire) { state := State.idle } }
  }
  when(source.io.seal.fire) { assert(!source.io.cancelPatch) }
}

class TessellationVertexPatchSourceSpec extends AnyFlatSpec {
  import WindowRecordTest._
  private def addi(rd: Int, rs: Int, imm: Int): BigInt =
    (BigInt(imm & 4095) << 20) | (BigInt(rs) << 15) | (BigInt(rd) << 7) | 0x13
  private def add(rd: Int, a: Int, b: Int): BigInt = (BigInt(b) << 20) | (BigInt(a) << 15) | (BigInt(rd) << 7) | 0x33
  private def address(rd: Int, base: Int, offset: Int): Seq[BigInt] = {
    val hi = (offset + 2048) >> 12; val lo = offset - (hi << 12)
    if (hi == 0) Seq(addi(rd, base, lo))
    else Seq((BigInt(hi) << 12) | (BigInt(rd) << 7) | 0x37, add(rd, base, rd), addi(rd, rd, lo))
  }
  private def vectorMemory(base: Int, reg: Int, write: Boolean): BigInt =
    (BigInt(1) << 25) | (BigInt(base) << 15) | (BigInt(6) << 12) | (BigInt(reg) << 7) | (if (write) 0x27 else 7)
  private def program(checkedTextures: Boolean): Seq[BigInt] = {
    val stride = 16 * 8 * 4
    val code = mutable.ArrayBuffer[BigInt](
      (BigInt(2) << 20) | (BigInt(8) << 15) | (BigInt(1) << 12) | (BigInt(7) << 7) | 0x13,
      add(7, 1, 7),
      (BigInt(3) << 30) | (BigInt(0x10) << 20) | (BigInt(16) << 15) | (BigInt(7) << 12) | 0x57
    )
    // Copy raw attribute position and original IDs; no interpolated stand-in.
    for ((in, out) <- Seq(0 -> 7, 1 -> 8, 2 -> 9, 3 -> 10, 5 -> 11, 4 -> 12, 6 -> 13, 0 -> 14)) {
      code ++= address(5, 7, in * stride); code += vectorMemory(5, 1, false)
      code ++= address(6, 7, out * stride); code += vectorMemory(6, 1, true)
    }
    if (checkedTextures) {
      def splat(rd: Int, value: Int): Seq[BigInt] =
        Seq(addi(10, 0, value), (BigInt(0x17) << 26) | (BigInt(1) << 25) | (10 << 15) | (4 << 12) | (rd << 7) | 0x57)
      def texture(fn: Int, field: Int, rd: Int, a: Int, b: Int): BigInt =
        (BigInt(fn) << 26) | (BigInt(1) << 25) | (b << 20) | (a << 15) | (field << 12) | (rd << 7) | 0x2b
      code ++= splat(26, 95)
      code ++= splat(27, 0)
      for (pair <- 0 until 8) code += texture(3, pair, 0, 27, 27)
      code += texture(5, 0, 1, 26, 27)
      code ++= address(6, 7, 14 * stride)
      code += vectorMemory(6, 1, true)
    }
    code += BigInt("30500073", 16); code.toVector
  }
  it should "drain canceled and failed VS patch replies and then seal a reused patch while CU0 awaits memory" in {
    verifyPatches(checkedTextures = false)
  }
  it should "read a checked texture at API unit 95 before publishing the owned vertex patch" in {
    verifyPatches(checkedTextures = true)
  }

  private def verifyPatches(checkedTextures: Boolean): Unit = {
    simulate(new TessellationVertexPatchSourceHarness(checkedTextures)) { d =>
      zero(d.io); d.reset.poke(true.B); d.clock.step(); d.reset.poke(false.B)
      val memory = new Memory(
        d.io.memoryRequest.bits,
        d.io.memoryResponse.bits,
        d.io.memoryRequest.valid,
        d.io.memoryRequest.ready,
        d.io.memoryResponse.valid,
        d.io.memoryResponse.ready
      )
      program(checkedTextures).zipWithIndex.foreach { case (w, i) => memory.putWord(0x1000 + 4 * i, w) }
      val root = 0x20000; val bindings = 0x21000; val image = 0x22000
      val level = 0x23000; val sampler = 0x24000; val texels = 0x25000
      val active = BigInt(1) << 31; val mapped = BigInt(95) << 21
      if (checkedTextures) {
        val ids = Seq[BigInt](7, 11, 13)
        val binding = bindings + 31 * 64
        def put(base: Int, words: Seq[BigInt]): Unit =
          words.zipWithIndex.foreach { case (word, i) => memory.putWord(base + 4 * i, word) }
        put(
          root,
          Seq[BigInt](SixStageTextureResources.rootMagic, 128, 1) ++ ids ++
            Seq[BigInt](0, 32, bindings, binding + 64, 0, image, image + 128, 0, sampler, 0, sampler + 64, 0, active) ++
            Seq.fill(7)(BigInt(0)) :+ mapped
        )
        put(binding, Seq[BigInt](SixStageTextureResources.bindingMagic, 64, 1) ++ ids ++ Seq[BigInt](0, 95))
        put(
          image,
          Seq[BigInt](0x47584901, 128, 1) ++ ids ++
            Seq[BigInt](
              0,
              0,
              TextureImageFormat.id("RGBA8"),
              0,
              0,
              1,
              1,
              1,
              1,
              texels,
              texels + 64,
              0,
              1,
              level,
              level + 128
            )
        )
        put(
          level,
          Seq[BigInt](0x47584c01, 128, 1) ++ ids ++
            Seq[BigInt](0, 0, 0, texels, texels + 64, 0, texels, 1, 1, 1, 1, 4, 0, 0, 0, 0, 0, 0, 4)
        )
        put(sampler, Seq[BigInt](0x47585301, 64, 1) ++ ids ++ Seq[BigInt](0, 1, 1, 0, 0, 0, 0, 0x41700000, 0, 3))
        memory.putWord(texels, BigInt("ff0000ff", 16))
      }
      def attr(v: Int, c: Int): BigInt = BigInt(0x3f000000L + v * 256 + c)
      for (v <- 0 until 16; c <- 0 until 4) memory.putWord(0x4000 + v * 16 + c * 4, attr(v, c))
      var compute = new HeldComputeRead(memory)
      var launches = 0
      var concurrentVertex = false
      def tick(): Unit = {
        memory.drive()
        memory.capture()
        d.io.computeTrap.expect(false.B)
        if (d.io.launched.peek().litToBoolean) launches += 1
        if (compute.isHolding) {
          val owned = d.io.graphicsOwned.peek().litValue
          assert(!owned.testBit(0), "vertex work acquired the held compute CU")
          d.io.computeActive.expect(true.B)
          d.io.computeCompletion.valid.expect(false.B)
          concurrentVertex = concurrentVertex || owned.testBit(1)
        }
        d.clock.step()
      }
      def until(operation: String)(done: => Boolean): Unit = {
        var cycles = 0
        while (!done && cycles < 12000) {
          tick()
          cycles += 1
        }
        assert(
          done,
          s"$operation stalled after $cycles cycles, launches=$launches, " +
            s"pending=${memory.pending.map(_.address.toString(16)).mkString(",")}, " +
            s"lastRequests=${memory.seen.takeRight(6).map(r => s"${r.address.toString(16)}/${r.write}").mkString(",")}"
        )
      }
      def view(v: VertexInputView, base: Int, bytes: Int): Unit = {
        v.base.poke(base.U); v.limit.poke((base + bytes).U); v.allocationBase.poke((base & ~63).U)
        v.allocationLimit.poke(((base + bytes + 63) & ~63).U)
      }
      def retireCompute(): Unit = {
        compute.expectHeld()
        d.io.computeActive.expect(true.B)
        d.io.computeCompletion.valid.expect(false.B)
        val graphicsEndRequestCount = memory.seen.size
        compute.release()
        until("compute retirement")(d.io.computeCompletion.valid.peek().litToBoolean)
        d.io.computeCompletion.bits.commandId.expect(77.U)
        d.io.computeCompletion.bits.status.expect(KernelCommandStatus.success)
        d.io.computeCompletion.bits.success.expect(true.B)
        d.io.computeCompletion.ready.poke(true.B)
        tick()
        d.io.computeCompletion.ready.poke(false.B)
        d.io.computeCompletion.valid.expect(false.B)
        d.io.computeActive.expect(false.B)
        compute.expectOnlyHeldRead()
        compute.expectStore()
        assert(
          memory.seen.drop(graphicsEndRequestCount).filter(_.write).map(_.address).toSeq == Seq(compute.outputAddress)
        )
      }
      val scratchBase = 0x100000
      val scratchBytes = d.p.prefixBytes(128, 1, 1)
      val finalClearLine = BigInt(scratchBase + scratchBytes - 64)
      val draws = Seq((2, 3, 3, 0), (1, 2, 4, 4), (3, 2, 1, 3), (0, 4, 2, 0))
      for (((first, count, instance, status), index) <- draws.zipWithIndex) {
        // A held compute miss would also block the next staging clear in
        // its L2 bank. Start a fresh cold compute read at each last clear.
        if (index >= 2)
          compute = new HeldComputeRead(memory, dataBase = 0x3000 + index * 4096, pc = 0x710000 + index * 4096)
        concurrentVertex = false
        val canceled = status == 4
        val rejected = status == 3
        d.io.holdInputReply.poke((canceled || rejected).B)
        d.io.rejectInputComponent.poke(rejected.B)
        if (index > 0) memory.holdResponseAt += finalClearLine
        val t = d.io.task.bits; zero(t); t.version.poke(1.U); t.taskId.poke(77.U)
        t.layout.inputVertices.poke(count.U); t.layout.inputComponents.poke(8.U)
        t.layout.outputVertices.poke(count.U); t.layout.outputComponents.poke(4.U)
        t.slice.version.poke(1.U); t.slice.firstOrdinal.poke(first.U); t.slice.count.poke(count.U)
        t.slice.firstInstance.poke(instance.U); t.slice.instances.poke(1.U)
        val draw = t.draw; draw.version.poke(1.U); draw.shaderPc.poke(0x1000.U)
        draw.input.version.poke(1.U); identity(draw.input.identity)
        draw.input.count.poke(8.U); draw.input.instances.poke(6.U)
        draw.input.firstVertex.poke(1.U); draw.input.baseInstance.poke(2.U)
        view(draw.input.bindings(0), 0x4000, 256); draw.input.bindings(0).stride.poke(16.U)
        draw.input.attributes(0).enabled.poke(true.B); draw.input.attributes(0).components.poke(4.U)
        draw.input.attributes(0).format.poke(VertexInputFormat.float32.U)
        view(draw.scratch, scratchBase, scratchBytes)
        draw.attributeSlots.poke(1.U); draw.varyingSlots.poke(1.U); draw.varyingMask.poke(15.U)
        draw.sampler.texWidth.poke(1.U); draw.sampler.texHeight.poke(1.U)
        for (c <- 0 until 8) {
          t.components(c).kind.poke((if (c < 4) 0 else 1).U)
          t.components(c).component.poke((c % 4).U)
        }
        d.io.stageTextures.foreach { stage =>
          stage.resources.version.poke(SixStageTextureResources.version.U)
          stage.resources.address.poke(root.U)
          stage.bindingMap.activeMask.poke(active.U)
          stage.bindingMap.words(7).poke(mapped.U)
        }
        d.io.task.valid.poke(true.B)
        until(s"patch ${index + 1} acceptance")(d.io.task.ready.peek().litToBoolean)
        tick()
        d.io.task.valid.poke(false.B)
        zero(t)
        d.io.stageTextures.foreach(zero)
        if (index > 0) {
          // The staging clear spans every L2 bank. At the final clear ACK, the only
          // remaining shader stores are in a different bank from the compute load.
          until("last VS staging clear")(memory.pending.exists(r => r.write && r.address == finalClearLine))
          assert(launches == index)
          compute.prepare(d.io.compute.bits, 77)
          d.io.compute.valid.poke(true.B)
          until("compute command acceptance")(d.io.compute.ready.peek().litToBoolean)
          tick()
          d.io.compute.valid.poke(false.B)
          until("compute load")(compute.readPending)
          compute.captureRead()
          d.io.computeActive.expect(true.B)
          memory.holdResponseAt -= finalClearLine
        }
        if (canceled || rejected) {
          until(s"reply to the first actual VS write for draw ${index + 1}")(
            d.io.heldInputReply.valid.peek().litToBoolean
          )
          d.io.heldInputReply.bits.status.expect((if (rejected) 1 else 0).U)
          val heldReply = d.io.heldInputReply.bits.peek().litValue
          compute.expectHeld()
          d.io.cancel.poke(canceled.B)
          for (_ <- 0 until 6) {
            tick()
            d.io.heldInputReply.valid.expect(true.B)
            assert(d.io.heldInputReply.bits.peek().litValue == heldReply)
            d.io.completion.valid.expect(false.B); d.io.sealedInput.expect(false.B)
            d.io.task.ready.expect(false.B); d.io.patchBusy.expect(true.B)
          }
          d.io.holdInputReply.poke(false.B)
        }
        until(s"patch ${index + 1} completion")(d.io.completion.valid.peek().litToBoolean)
        d.io.completion.bits.status.expect(status.U); d.io.completion.bits.taskId.expect(77.U)
        d.io.completion.bits.vertices.expect((if (status == 0) count else 1).U)
        d.io.completion.bits.words.expect((if (canceled) 1 else if (rejected) 0 else 8 * count).U)
        if (status == 0) {
          d.io.completion.bits.source.status.expect(0.U); d.io.completion.bits.source.batches.expect(1.U)
          d.io.completion.bits.source.localBatches.expect(0.U); d.io.completion.bits.source.spilledBatches.expect(0.U)
          d.io.completion.bits.source.restarts.expect(0.U)
        }
        d.io.sealedInput.expect((status == 0).B); d.io.patchBusy.expect(true.B); d.io.sourceBusy.expect(true.B)
        val held = d.io.completion.bits.peek().litValue
        for (_ <- 0 until 5) {
          tick(); assert(d.io.completion.bits.peek().litValue == held); d.io.task.ready.expect(false.B)
        }
        d.io.completion.ready.poke(true.B); tick(); d.io.completion.ready.poke(false.B)
        d.io.cancel.poke(false.B)
        d.io.rejectInputComponent.poke(false.B)
        d.io.sourceBusy.expect(false.B); d.io.patchBusy.expect(true.B)
        for (v <- 0 until count; c <- 0 until 8) {
          val vertexId = 1 + first + v
          val expected =
            if (rejected || (canceled && (v != 0 || c != 0))) BigInt(0)
            else if (c < 4) attr(vertexId, c)
            else if (checkedTextures && c == 7) BigInt("3f800000", 16)
            else Vector(BigInt(instance), BigInt(vertexId), BigInt(2), attr(vertexId, 0))(c - 4)
          zero(d.io.inspect.bits); d.io.inspect.bits.vertex.poke(v.U); d.io.inspect.bits.component.poke(c.U)
          d.io.inspect.valid.poke(true.B)
          until("patch SRAM read acceptance")(d.io.inspect.ready.peek().litToBoolean)
          tick()
          d.io.inspect.valid.poke(false.B)
          until("patch SRAM read reply")(d.io.inspected.valid.peek().litToBoolean)
          d.io.inspected.bits.status.expect(0.U); d.io.inspected.bits.data.expect(expected.U)
          for (_ <- 0 until 2) {
            tick(); d.io.inspected.valid.expect(true.B); d.io.inspected.bits.data.expect(expected.U)
          }
          d.io.inspected.ready.poke(true.B); tick(); d.io.inspected.ready.poke(false.B)
        }
        compute.expectOnlyHeldRead()
        d.io.end.valid.poke(true.B)
        until("patch close")(d.io.end.ready.peek().litToBoolean)
        tick()
        d.io.end.valid.poke(false.B)
        d.io.patchBusy.expect(false.B)
        if (index > 0) {
          assert(concurrentVertex, s"VS draw ${index + 1} did not run on CU1 while CU0 waited")
          retireCompute()
        }
      }
      assert(launches == draws.size, "VS work did not execute exactly once per patch")
      if (checkedTextures) assert(memory.seen.exists(r => r.address == texels && !r.write))
    }
  }
}
