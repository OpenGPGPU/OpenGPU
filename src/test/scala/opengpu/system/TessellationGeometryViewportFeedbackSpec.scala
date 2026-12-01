package opengpu.system

import chisel3._
import chisel3.reflect.DataMirror
import chisel3.util._
import opengpu.config.GpuConfig
import opengpu.core.memory.{ComputeMemoryRequest, ComputeMemoryResponse}
import opengpu.graphics._
import opengpu.graphics.WindowRecordTest.{Memory, identity, zero}
import opengpu.testutil.GraphicsTestResolution
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec

/** Executes the GS on the physical CU pool. The input is one typed TES result, and memory is a delayed bus peer. */
private class TessellationGeometryViewportFeedbackHarness extends Module {
  private val config = GpuConfig(lanes = 4, warps = 1, l2Sets = 8, l2Ways = 2)
  private val p = VertexShaderStageConfig(varyings = 1)
  private val transactions = GpuSystem.totalMemoryTransactions(2, 4, 8)
  val io = IO(new Bundle {
    val task = Flipped(Decoupled(new TessellationGeometryViewportTask(p, 4)))
    val out = Decoupled(new GeometryWindowPrimitive(p))
    val provenance = Valid(new TessellationGeometryViewportProvenance(4))
    val completion = Decoupled(new TessellationGeometryViewportCompletion(4))
    val memoryRequest = Decoupled(new ComputeMemoryRequest(config, 64, transactions))
    val memoryResponse = Flipped(Decoupled(new ComputeMemoryResponse(64, transactions)))
    val feedback = new TransformFeedbackPipelineIO(config)
    val cancel = Input(Bool())
    val drained = Output(Bool())
  })
  private val viewport = Module(new TessellationGeometryViewportPipeline(config, p, 4, 2, 0, transformFeedback = true))
  private val system = Module(
    new GpuSystem(
      config,
      numComputeUnits = 2,
      commandIdWidth = 4,
      enableGraphicsKernels = true,
      geometryAvailable = true,
      graphicsHostTransactions = 8,
      instructionCacheSets = 4,
      instructionCacheWays = 1,
      vectorCacheSets = 4,
      vectorCacheWays = 1
    )
  )
  private def tie(x: Data): Unit = x match {
    case record: Record                                                => record.elements.values.foreach(tie)
    case vector: Vec[_]                                                => vector.foreach(tie)
    case b: Bool if DataMirror.directionOf(b) == ActualDirection.Input => b := false.B
    case s: SInt if DataMirror.directionOf(s) == ActualDirection.Input => s := 0.S
    case u: UInt if DataMirror.directionOf(u) == ActualDirection.Input => u := 0.U
    case _                                                             => ()
  }
  tie(system.io)
  viewport.io.task <> io.task
  io.out <> viewport.io.out
  io.provenance := viewport.io.outProvenance
  io.completion <> viewport.io.completion
  io.feedback <> viewport.io.feedback.get
  viewport.io.ownerTransportDrained := true.B
  viewport.io.cancel := io.cancel
  viewport.io.invalidate.valid := false.B
  viewport.io.invalidate.bits := 0.U.asTypeOf(viewport.io.invalidate.bits)
  viewport.io.invalidateDone.ready := true.B
  io.drained := viewport.io.drained
  system.io.graphicsKernels.get <> viewport.io.shared
  system.io.graphicsHostRequest <> viewport.io.memoryRequest
  viewport.io.memoryResponse <> system.io.graphicsHostResponse
  system.io.graphicsDrained := !viewport.io.busy
  system.io.graphicsShaderL1Invalidate.ready := true.B
  io.memoryRequest <> system.io.memoryRequest
  system.io.memoryResponse <> io.memoryResponse
}

class TessellationGeometryViewportFeedbackSpec extends AnyFlatSpec {
  private def addi(rd: Int, value: Int): BigInt = BigInt((value << 20) | (rd << 7) | 0x13)
  private def geometry(op: Int, rd: Int = 0, rs1: Int = 0, rs2: Int = 0): BigInt =
    BigInt((op << 25) | (rs2 << 20) | (rs1 << 15) | (rd << 7) | 0x0b)

  // Emit both actual TES vertices, preserving their different flat varying values in the GS output.
  private val shader = (0 until 2).flatMap { vertex =>
    Seq(addi(1, vertex)) ++ (0 until 5).flatMap { component =>
      Seq(addi(2, component), geometry(32, 3, 1, 2), geometry(33, rs1 = 2, rs2 = 3))
    } ++ Seq(geometry(35))
  } ++ Seq(geometry(36), BigInt("30500073", 16))

  it should "capture raw GS words and retire capture stores and window output under the same TES owner" in {
    val side = math.min(4, math.min(GraphicsTestResolution.width, GraphicsTestResolution.height))
    simulate(new TessellationGeometryViewportFeedbackHarness) { dut =>
      zero(dut.io)
      dut.reset.poke(true.B); dut.clock.step(2); dut.reset.poke(false.B)
      val feedback = dut.io.feedback
      val gsMemory = new Memory(
        dut.io.memoryRequest.bits,
        dut.io.memoryResponse.bits,
        dut.io.memoryRequest.valid,
        dut.io.memoryRequest.ready,
        dut.io.memoryResponse.valid,
        dut.io.memoryResponse.ready
      )
      val capture = new Memory(
        feedback.memoryRequest.bits,
        feedback.memoryResponse.bits,
        feedback.memoryRequest.valid,
        feedback.memoryRequest.ready,
        feedback.memoryResponse.valid,
        feedback.memoryResponse.ready
      )
      val pc = 0x900000
      val line = BigInt(0x130000)
      val base = line + 4
      val root = BigInt("80000030", 16)
      val first = BigInt("01020304", 16)
      val provoking = BigInt("aabbccdd", 16)
      for ((word, index) <- shader.zipWithIndex) gsMemory.putWord(pc + index * 4, word)
      for (offset <- 0 until 64) capture.bytes(line + offset) = 0x5a
      capture.beforeRequest = request => {
        assert(request.write && request.address == line && request.tag == 0)
        feedback.memorySatp.expect(root.U)
      }

      var rendered = 0
      var recorded = 0
      def tick(): Unit = {
        gsMemory.drive(); capture.drive()
        if (feedback.recorded.valid.peek().litToBoolean) {
          val result = feedback.recorded.bits
          result.identity.context.expect(7.U); result.identity.pass.expect(11.U);
          result.identity.generation.expect(13.U)
          result.sequence.expect(29.U); result.root.expect(root.U); result.cookie.expect(23.U)
          result.status.expect(0.U); result.bytes.expect(8.U)
          recorded += 1
        }
        if (dut.io.out.valid.peek().litToBoolean && dut.io.out.ready.peek().litToBoolean) {
          val out = dut.io.out.bits
          out.inputPrimitiveId.expect(31.U); out.invocationId.expect(0.U)
          val original = dut.io.provenance
          original.valid.expect(true.B); original.bits.tesTaskId.expect(41.U); original.bits.tesSequence.expect(7.U)
          original.bits.tesLanguagePatchId.expect(123.U); original.bits.gsTaskId.expect(501.U)
          original.bits.inputSequence.expect(99.U); original.bits.firstOutputSequence.expect(29.U)
          val raster = out.window.clipped.primitive
          raster.sequence.expect(29.U); raster.vertexCount.expect(2.U); raster.provokingVertex.expect(1.U)
          raster.vertices(0).varyings(0)(0).expect(provoking.U); raster.vertices(1).varyings(0)(0).expect(provoking.U)
          out.window.vertices(0).screenX.expect((side * 64).S); out.window.vertices(1).screenX.expect((side * 192).S)
          rendered += 1
        }
        gsMemory.capture(); capture.capture(); dut.clock.step()
      }
      def until(label: String)(condition: => Boolean): Unit = {
        var remaining = 12000
        while (!condition && remaining > 0) { tick(); remaining -= 1 }
        assert(condition, s"$label stalled at cycle ${capture.cycle}")
      }
      def control(action: Int, status: Int, count: Int, capacity: Int = 48): Unit = {
        val command = feedback.command
        zero(command.bits)
        command.bits.action.poke(action.U); command.bits.state.root.poke(root.U)
        val desc = command.bits.state.descriptor
        desc.context.poke(7.U); desc.cookie.poke(23.U); desc.program.poke(9.U); desc.kind.poke(1.U)
        desc.interleaved.poke(true.B); desc.buffers.poke(1.U)
        desc.components(0).poke(1.U); desc.selectors(0).poke(4.U)
        desc.views(0).base.poke(base.U); desc.views(0).limit.poke((base + capacity).U)
        command.valid.poke(true.B); until("feedback command")(command.ready.peek().litToBoolean)
        tick(); command.valid.poke(false.B)
        val reply = feedback.commandReply
        until("feedback reply")(reply.valid.peek().litToBoolean)
        reply.bits.status.expect(status.U); reply.bits.applied.expect(true.B)
        reply.bits.state.offsets(0).expect((count * 8).U)
        reply.bits.state.primitives.expect(count.U); reply.bits.state.vertices.expect((count * 2).U)
        reply.ready.poke(true.B); tick(); reply.ready.poke(false.B)
      }
      def draw(discard: Boolean, captureMode: Int): Unit = {
        val request = dut.io.task
        zero(request.bits)
        request.bits.source.commandId.poke(4.U)
        val raw = request.bits.source.raw
        raw.tesTaskId.poke(41.U); raw.tesSequence.poke(7.U)
        val link = raw.link
        link.version.poke(1.U); identity(link.identity)
        link.expectedTesTaskId.poke(41.U); link.expectedTesSequence.poke(7.U); link.tesLanguagePatchId.poke(123.U)
        link.gsTaskId.poke(501.U); link.gsInputPrimitiveId.poke(31.U)
        link.inputSequence.poke(99.U); link.firstOutputSequence.poke(29.U); link.tesOutputComponents.poke(5.U)
        val program = link.program
        identity(program.identity)
        program.inputVertices.poke(2.U); program.inputComponents.poke(5.U); program.invocations.poke(1.U)
        program.outputTopology.poke(1.U); program.maxVertices.poke(2.U); program.outputComponents.poke(5.U)
        program.fragmentVaryingSlots.poke(1.U); program.programVersion.poke(1.U); program.flatMask.poke(1.U)
        program.pc.poke(pc.U); program.code.base.poke(pc.U); program.code.limit.poke((pc + shader.size * 4).U)
        program.code.allocationBase.poke(pc.U)
        program.code.allocationLimit.poke((pc + ((shader.size * 4 + 63) & ~63)).U)
        for (component <- 0 until 5) {
          link.evaluationComponents(component).valid.poke(true.B)
          link.evaluationComponents(component).component.poke(component.U)
          program.inputSources(component).poke(component.U)
          program.outputSources(component).valid.poke(true.B); program.outputSources(component).bits.poke(component.U)
        }
        program.vertexVaryingSlots.poke(1.U)
        raw.vertices(0)(0).poke("hbf000000".U); raw.vertices(1)(0).poke("h3f000000".U)
        raw.vertices(0)(3).poke("h3f800000".U); raw.vertices(1)(3).poke("h3f800000".U)
        raw.vertices(0)(4).poke(first.U); raw.vertices(1)(4).poke(provoking.U)
        val viewport = request.bits.viewport
        viewport.version.poke(1.U); viewport.extentX.poke(side.U); viewport.extentY.poke(side.U)
        viewport.farDepth.poke("h3f800000".U)
        val scope = feedback.scope
        scope.context.poke(7.U); scope.root.poke(root.U); scope.program.poke(9.U)
        scope.cookie.poke(23.U); scope.mode.poke(captureMode.U); scope.rasterDiscard.poke(discard.B)
        request.valid.poke(true.B); until("TES result admission")(request.ready.peek().litToBoolean)
        tick(); request.valid.poke(false.B)
        zero(request.bits); zero(scope)
      }
      def finish(status: Int, stage: Int, windows: Int): Unit = {
        val reply = dut.io.completion
        until("viewport retirement")(reply.valid.peek().litToBoolean)
        reply.bits.status.expect(status.U); reply.bits.faultStage.expect(stage.U)
        reply.bits.sourceValid.expect(true.B); reply.bits.provenance.tesLanguagePatchId.expect(123.U)
        reply.bits.counts.mappedInputs.expect(1.U); reply.bits.counts.clipInputs.expect(windows.U)
        reply.bits.counts.preparedParts.expect(windows.U); reply.bits.counts.droppedMapped.expect((1 - windows).U)
        assert(capture.pending.isEmpty && capture.reply.isEmpty && capture.held.isEmpty)
        val snapshot = reply.bits.peek().litValue
        for (_ <- 0 until 4) {
          tick(); assert(reply.bits.peek().litValue == snapshot); dut.io.task.ready.expect(false.B)
        }
        dut.io.cancel.poke(false.B); reply.ready.poke(true.B); tick(); reply.ready.poke(false.B)
        until("healthy owner drain")(dut.io.drained.peek().litToBoolean)
      }
      def holdStore(start: Int, cancel: Boolean = false): Unit = {
        until("owned capture store")(capture.pending.nonEmpty)
        assert(capture.pending.head.mask == (BigInt(255) << start))
        if (cancel) { dut.io.cancel.poke(true.B); capture.faultAt = Set(line) }
        for (_ <- 0 until 12) {
          tick()
          dut.io.completion.valid.expect(false.B); dut.io.out.valid.expect(false.B);
          feedback.recorded.valid.expect(false.B)
        }
        capture.holdResponses = false
      }

      dut.io.out.ready.poke(true.B)
      control(TransformFeedbackAction.begin, status = 0, count = 0)
      capture.holdResponses = true
      draw(discard = false, captureMode = 1); holdStore(start = 4); finish(status = 0, stage = 0, windows = 1)
      capture.holdResponses = true
      draw(discard = true, captureMode = 1); holdStore(start = 12); finish(status = 0, stage = 0, windows = 0)
      assert(rendered == 1 && recorded == 2)
      for (offset <- Seq(0, 8)) {
        assert(capture.word(base + offset) == first && capture.word(base + offset + 4) == provoking)
      }
      assert(capture.word(line) == 0x5a5a5a5a && capture.word(base + 16) == 0x5a5a5a5a)

      capture.holdResponses = true
      draw(discard = false, captureMode = 1); holdStore(start = 20, cancel = true)
      finish(status = 3, stage = 5, windows = 0)
      control(TransformFeedbackAction.end, status = 3, count = 2)
      control(TransformFeedbackAction.begin, status = 0, count = 0, capacity = 4)
      draw(discard = false, captureMode = 1); finish(status = 1, stage = 5, windows = 0)
      control(TransformFeedbackAction.end, status = 1, count = 0)
      draw(discard = false, captureMode = 2); finish(status = 0, stage = 0, windows = 1)
      assert(rendered == 2 && recorded == 2 && capture.seen.size == 3)
    }
  }
}
