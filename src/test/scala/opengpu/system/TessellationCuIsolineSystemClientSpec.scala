package opengpu.system
import opengpu.graphics.tessellation._

import chisel3._
import chisel3.util._
import chisel3.reflect.DataMirror
import java.nio.{ByteBuffer, ByteOrder}
import java.nio.file.{Files, Paths}
import opengpu.config.GpuConfig
import opengpu.core.memory.{ComputeMemoryRequest, ComputeMemoryResponse}
import opengpu.graphics._
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec
import scala.collection.mutable

private class TessellationSystemHarness(
    config: GpuConfig,
    tessellationUniforms: Boolean = false,
    cus: Int = 1,
    sixStageTexture: Boolean = false,
    evaluationPatch: Boolean = false,
    groupedTexture: Boolean = false
) extends Module {
  val gpu = Module(
    new GpuSystem(
      config,
      numComputeUnits = cus,
      commandIdWidth = 4,
      transactionsPerCu = 4,
      enableGraphicsKernels = true,
      geometryAvailable = true,
      tessellationAvailable = true,
      evaluationPatchAvailable = evaluationPatch,
      instructionCacheSets = 4,
      instructionCacheWays = 1,
      vectorCacheSets = 4,
      vectorCacheWays = 1
    )
  )
  val client = Module(
    new TessellationCuIsolineSystemClient(
      config,
      4,
      cus,
      tessellationUniforms,
      evaluationPatchAvailable = evaluationPatch,
      sixStageTexture = sixStageTexture,
      groupedTexture = groupedTexture
    )
  )
  val io = IO(new Bundle {
    val system = chiselTypeOf(gpu.io); val task = Flipped(Decoupled(chiselTypeOf(client.io.task.bits)))
    val opened = Decoupled(UInt(2.W)); val seal = Flipped(Decoupled(Bool()))
    val out = Decoupled(new EvaluatedIsolinePrimitive); val completion = Decoupled(new TessellationCuIsolineCompletion)
    val cancel = Input(Bool()); val trap = Decoupled(new TaggedGraphicsTrap(config, 4, cus))
    val uniformMemoryRequest =
      if (tessellationUniforms) Some(Decoupled(new opengpu.core.memory.ComputeMemoryRequest(config, 64, 2))) else None
    val uniformMemoryResponse =
      if (tessellationUniforms) Some(Flipped(Decoupled(new opengpu.core.memory.ComputeMemoryResponse(64, 2)))) else None
    val samplerMemoryRequest = if (sixStageTexture) Some(Decoupled(new ComputeMemoryRequest(config, 64, 4))) else None
    val samplerMemoryResponse =
      if (sixStageTexture) Some(Flipped(Decoupled(new ComputeMemoryResponse(64, 4)))) else None
    val load = if (evaluationPatch) Some(Flipped(Decoupled(new TessellationPatchAccess))) else None
    val reply = if (evaluationPatch) Some(Decoupled(new TessellationContextReply)) else None
    val groupMemoryRequest = if (groupedTexture) Some(Decoupled(new ComputeMemoryRequest(config, 64, 16))) else None
    val groupMemoryResponse =
      if (groupedTexture) Some(Flipped(Decoupled(new ComputeMemoryResponse(64, 16)))) else None
    val groupResults = if (groupedTexture) Some(Output(Vec(2, Valid(new NativeRgba8TextureResult)))) else None
    val groupBusy = if (groupedTexture) Some(Output(Bool())) else None
    val evaluationOwned = Output(Bool())
  })
  private def tie(d: Data): Unit = d match {
    case r: Record => r.elements.values.foreach(tie); case v: Vec[_] => v.foreach(tie)
    case b: Bool if DataMirror.directionOf(b) == ActualDirection.Input => b := false.B
    case u: UInt if DataMirror.directionOf(u) == ActualDirection.Input => u := 0.U
    case s: SInt if DataMirror.directionOf(s) == ActualDirection.Input => s := 0.S
    case _                                                             => ()
  }
  tie(client.io); io.system <> gpu.io; client.io.shared <> gpu.io.graphicsKernels.get
  client.io.task <> io.task; io.opened <> client.io.opened; client.io.seal <> io.seal
  io.out <> client.io.out; io.completion <> client.io.completion; client.io.cancel := io.cancel
  io.trap <> client.io.trap
  if (tessellationUniforms) {
    io.uniformMemoryRequest.get <> client.io.uniformMemoryRequest.get
    client.io.uniformMemoryResponse.get <> io.uniformMemoryResponse.get
  }
  if (sixStageTexture) {
    io.samplerMemoryRequest.get <> client.io.samplerMemoryRequest.get
    client.io.samplerMemoryResponse.get <> io.samplerMemoryResponse.get
  }
  if (evaluationPatch) {
    client.io.load <> io.load.get
    io.reply.get <> client.io.reply
  }
  if (groupedTexture) {
    val pool = Module(new NativeRgba8TexturePool(config, cus, clients = 2, sharedOutstandingRows = 16))
    tie(pool.io)
    val grouped = client.io.samplerGrouped.get
    pool.io.client <> grouped.client
    pool.io.cuMask := grouped.cuMask
    io.groupMemoryRequest.get <> pool.io.memoryRequest(0)
    pool.io.memoryResponse(0) <> io.groupMemoryResponse.get
    assert(!pool.io.pageWalk(0).valid)
    for (i <- 0 until 2) {
      io.groupResults.get(i).valid := pool.io.client(i).response.fire
      io.groupResults.get(i).bits := pool.io.client(i).response.bits
    }
    io.groupBusy.get := pool.io.busy
  }
  val evaluation = RegInit(false.B)
  when(client.io.shared.launch.fire) { evaluation := client.io.shared.geometryTask.get.valid }
  when(client.io.shared.completion.fire) { evaluation := false.B }
  io.evaluationOwned := evaluation && client.io.shared.owned.orR
}

class TessellationCuIsolineSystemClientSpec extends AnyFlatSpec {
  private def zero(d: Data): Unit = d match {
    case r: Record => r.elements.values.foreach(zero); case v: Vec[_] => v.foreach(zero)
    case b: Bool if DataMirror.directionOf(b) == ActualDirection.Input => b.poke(false.B)
    case u: UInt if DataMirror.directionOf(u) == ActualDirection.Input => u.poke(0.U)
    case s: SInt if DataMirror.directionOf(s) == ActualDirection.Input => s.poke(0.S)
    case _                                                             => ()
  }
  private def vector(fn: Int, form: Int, rd: Int, vs1: Int): BigInt =
    (BigInt(fn) << 26) | (BigInt(1) << 25) | (BigInt(vs1) << 15) | (BigInt(form) << 12) | (BigInt(rd) << 7) | 0x57
  private def patch(fn: Int, vs1: Int = 0, vs2: Int = 0): BigInt =
    (BigInt(fn) << 26) | (BigInt(1) << 25) | (BigInt(vs2) << 20) | (BigInt(vs1) << 15) | 0x2b
  private def geo(fn: Int, rd: Int = 0, rs1: Int = 0, rs2: Int = 0): BigInt =
    (BigInt(fn) << 25) | (BigInt(rs2) << 20) | (BigInt(rs1) << 15) | (BigInt(rd) << 7) | 0x0b

  it should "route real TCS and TES samples through their retained texture stages and drain late replies" in {
    val config = GpuConfig(lanes = 4, warps = 2, l2Sets = 8, l2Ways = 2)
    val original = sys.props.get("opengpu.tessellationTexturePrograms").map(Paths.get(_))
    val linked = original.nonEmpty
    val grouped = sys.props.get("opengpu.tessellationGroupedTexture").contains("1")
    val buffer = sys.props.get("opengpu.tessellationBufferTexture").contains("1")
    require(!buffer || (linked && !grouped), "buffer textures require the original linked buffer programs")
    original.foreach { dir =>
      assert(Files.readString(dir.resolve("layout.args")).trim == "2 4 2 4 0 5")
    }
    simulate(
      new TessellationSystemHarness(
        config,
        tessellationUniforms = true,
        cus = 2,
        sixStageTexture = true,
        evaluationPatch = linked,
        groupedTexture = grouped
      )
    ) { d =>
      zero(d.io); d.reset.poke(true.B); d.clock.step(2); d.reset.poke(false.B)
      val sys = d.io.system
      sys.graphicsDrained.poke(true.B); sys.graphicsShaderL1Invalidate.ready.poke(true.B)
      d.io.trap.ready.poke(true.B); d.io.out.ready.poke(true.B)
      val program = new WindowRecordTest.Memory(
        sys.memoryRequest.bits,
        sys.memoryResponse.bits,
        sys.memoryRequest.valid,
        sys.memoryRequest.ready,
        sys.memoryResponse.valid,
        sys.memoryResponse.ready
      )
      val sampler = new WindowRecordTest.Memory(
        d.io.samplerMemoryRequest.get.bits,
        d.io.samplerMemoryResponse.get.bits,
        d.io.samplerMemoryRequest.get.valid,
        d.io.samplerMemoryRequest.get.ready,
        d.io.samplerMemoryResponse.get.valid,
        d.io.samplerMemoryResponse.get.ready
      )
      val groupMemory = d.io.groupMemoryRequest.map { request =>
        val response = d.io.groupMemoryResponse.get
        new WindowRecordTest.Memory(
          request.bits,
          response.bits,
          request.valid,
          request.ready,
          response.valid,
          response.ready
        )
      }
      val texelMemory = groupMemory.getOrElse(sampler)

      def addi(rd: Int, value: Int): BigInt = (BigInt(value) << 20) | (BigInt(rd) << 7) | 0x13
      val samplePrefix = Vector(
        BigInt("0104f057", 16),
        addi(10, 95),
        vector(23, 4, 5, 10),
        vector(23, 3, 6, 1),
        vector(23, 3, 2, 0),
        BigInt("3f000537", 16),
        vector(23, 4, 7, 10),
        patch(3, 7, 7)
      ) ++ (1 until 8).map(pair => patch(3, 2, 2) | (BigInt(pair) << 12)) ++
        Vector(patch(4, 5, 6) | (BigInt(3) << 7))
      val control = samplePrefix ++ Vector(
        BigInt("3f800537", 16),
        vector(23, 4, 8, 10),
        vector(23, 3, 4, 7),
        patch(20, vs1 = 8),
        patch(22, vs1 = 2, vs2 = 4),
        vector(23, 3, 4, 15),
        patch(20, vs1 = 3),
        patch(22, vs1 = 2, vs2 = 4),
        BigInt(0x0b),
        BigInt("30500073", 16)
      )
      val evaluation = samplePrefix ++ Vector(
        geo(32, 2),
        geo(33, rs2 = 2),
        vector(16, 2, 12, 0) | (BigInt(3) << 20),
        addi(10, 1),
        geo(33, rs1 = 10, rs2 = 12),
        geo(35),
        geo(36),
        BigInt("30500073", 16)
      )
      for ((pc, name, manual) <- Seq((0x1000, "tcs", control), (0x2000, "tes", evaluation))) {
        val code = original.fold(manual) { dir =>
          val bytes = Files.readAllBytes(dir.resolve(s"native-$name.words"))
          assert(bytes.nonEmpty && bytes.length <= 2048 && bytes.length % 4 == 0)
          val words = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
          Vector.fill(bytes.length / 4)(BigInt(Integer.toUnsignedLong(words.getInt())))
        }
        code.zipWithIndex.foreach { case (word, index) => program.putWord(pc + index * 4, word) }
      }

      case class Stage(id: Int, slot: Int, root: Int, value: BigInt) {
        val bindings = root + 0x1000
        val selected = bindings + slot * 64
        val image = root + 0x2000
        val level = root + 0x3000
        val samplerState = root + 0x4000
        val texels = root + 0x5000
        val active = BigInt(1) << slot
        val map = Vector.tabulate(8)(i => if (i == slot / 4) BigInt(95) << (7 * (slot % 4)) else BigInt(0))
      }
      val stages = Seq(
        Stage(4, 17, 0x10000, BigInt(if (grouped) "ff0000ff" else "40000000", 16)),
        Stage(5, 31, 0x20000, BigInt(if (grouped) "ff000080" else if (linked) "3fc00000" else "41500000", 16))
      )
      val format = TextureImageFormat.id(if (grouped) "RGBA8" else if (linked) "R32F" else "R32UI")
      val resultType = if (linked || grouped) 0 else 1
      val target = if (buffer) TextureImageTarget.buffer else TextureImageTarget.image2D
      val bufferCount = 2
      val secondBufferTexel = 4.5f
      val identity = Seq[BigInt](7, 11, 13)
      def words(address: Int, values: Seq[BigInt]): Unit =
        values.zipWithIndex.foreach { case (value, index) => sampler.putWord(address + 4 * index, value) }
      for (s <- stages) {
        words(
          s.root,
          Seq[BigInt](SixStageTextureResources.rootMagic, 128, 1) ++ identity ++ Seq[BigInt](
            s.id,
            s.slot + 1,
            s.bindings,
            s.selected + 64,
            0,
            s.image,
            s.image + 128,
            0,
            if (buffer) 0 else s.samplerState,
            0,
            if (buffer) 0 else s.samplerState + 64,
            0,
            s.active
          ) ++ s.map
        )
        words(
          s.selected,
          Seq[BigInt](SixStageTextureResources.bindingMagic, 64, 1) ++ identity ++
            Seq[BigInt](s.id, 95, 0, 0, resultType, target)
        )
        words(
          s.image,
          Seq[BigInt](BigInt("47584901", 16), 128, 1) ++ identity ++ Seq[BigInt](
            0,
            target,
            format,
            0,
            0,
            1,
            1,
            1,
            1,
            s.texels,
            s.texels + 64,
            0,
            1,
            s.level,
            s.level + 128,
            0
          )
        )
        words(
          s.level,
          Seq[BigInt](BigInt("47584c01", 16), 128, 1) ++ identity ++ Seq[BigInt](
            0,
            target,
            0,
            s.texels,
            s.texels + 64,
            0,
            s.texels,
            1,
            1,
            1,
            1,
            if (buffer) 0 else 4,
            0,
            0,
            0,
            0,
            0,
            0,
            4
          )
        )
        if (buffer) {
          words(s.image + 28 * 4, Seq[BigInt](bufferCount, bufferCount * 4))
          words(s.level + 25 * 4, Seq[BigInt](bufferCount, bufferCount * 4))
          sampler.putWord(s.texels + 4, BigInt(java.lang.Float.floatToRawIntBits(secondBufferTexel)))
        } else {
          words(
            s.samplerState,
            Seq[BigInt](BigInt("47585301", 16), 64, 1) ++ identity ++
              Seq[BigInt](0, if (grouped) 1 else 0, if (grouped) 1 else 0, 0, 0, 0, 0, 0x41700000, 0, 3)
          )
        }
        sampler.putWord(s.texels, s.value)
        groupMemory.foreach(_.putWord(s.texels, s.value))
      }

      val t = d.io.task.bits.patch
      val ctl = t.control
      ctl.patch.context.taskId.poke(31.U)
      val vertices = if (linked) 2 else 4
      ctl.patch.context.layout.inputVertices.poke((if (linked) vertices else 1).U)
      ctl.patch.context.layout.inputComponents.poke((if (linked) 4 else 0).U)
      ctl.patch.context.layout.outputVertices.poke(vertices.U)
      ctl.patch.context.layout.outputComponents.poke((if (linked) 4 else 0).U)
      ctl.kernel.kernelPc.poke(0x1000.U)
      for (i <- 0 until 3) {
        ctl.kernel.gridSize(i).poke(1.U); ctl.kernel.localSize(i).poke((if (i == 0) vertices else 1).U)
      }
      ctl.bases(1).poke(config.lanes.U)
      t.commandId.poke(3.U); t.evaluationKernel.kernelPc.poke(0x2000.U);
      t.outputComponents.poke((if (linked) 5 else 2).U)

      val segments = if (grouped) 1 else 2
      val endpoints =
        if (grouped) Seq(BigInt(0), BigInt("3f800000", 16))
        else Seq(BigInt(0), BigInt("3f000000", 16), BigInt("3f800000", 16))
      val normalized = 128.0f / 255.0f
      val expectedSample = if (grouped) BigInt(java.lang.Float.floatToRawIntBits(normalized)) else stages.last.value
      val expectedExport = java.lang.Float.floatToRawIntBits(if (grouped) normalized + normalized + 1.0f else 4.0f)
      val inputPosition = Seq(BigInt("3e800000", 16), BigInt(0), BigInt(0), BigInt("3f800000", 16))
      var outputs = 0
      var allowTrap = false
      val groupedResults = Array.fill(2)(0)
      def tick(): Unit = {
        program.drive(); sampler.drive()
        groupMemory.foreach(_.drive())
        program.capture(); sampler.capture()
        groupMemory.foreach(_.capture())
        d.io.uniformMemoryRequest.get.valid.expect(false.B)
        d.io.groupResults.foreach(_.zipWithIndex.foreach { case (event, stage) =>
          if (event.valid.peek().litToBoolean && event.bits.status.peek().litValue == 0) {
            event.bits.fallback.expect(false.B)
            event.bits.identity.generation.expect(13.U)
            groupedResults(stage) += 1
          }
        })
        if (d.io.trap.valid.peek().litToBoolean) {
          assert(allowTrap, s"unexpected trap ${d.io.trap.bits.peek()}")
          d.io.trap.bits.taskId.expect(3.U)
        }
        if (d.io.out.valid.peek().litToBoolean) {
          val segment = outputs % segments
          for (i <- 0 until 2) {
            val vertex = d.io.out.bits.vertices(i)
            if (linked) {
              inputPosition.zipWithIndex.foreach { case (value, component) => vertex(component).expect(value.U) }
              val export = if (buffer) {
                val texel = if (segment + i == segments) secondBufferTexel else 1.5f
                java.lang.Float.floatToRawIntBits(texel + bufferCount)
              } else expectedExport
              vertex(4).expect(export.U)
            } else {
              vertex(0).expect(endpoints(segment + i).U)
              vertex(1).expect(expectedSample.U)
            }
          }
          outputs += 1
        }
        d.clock.step()
      }
      def until(label: String)(ready: => Boolean): Unit = {
        var cycles = 0
        while (!ready && cycles < 25000) { tick(); cycles += 1 }
        assert(ready, s"$label stalled after $cycles cycles")
      }
      def start(): Unit = {
        val capture = d.io.task.bits.textureTask.get
        for (id <- Seq(capture.workIdentity, capture.namespace.identity)) {
          id.context.poke(7.U); id.pass.poke(11.U); id.generation.poke(13.U)
        }
        for (s <- stages) {
          val stage = capture.namespace.stage(s.id)
          stage.resources.version.poke(2.U); stage.resources.address.poke(s.root.U)
          stage.bindingMap.activeMask.poke(s.active.U)
          stage.bindingMap.words.zip(s.map).foreach { case (word, value) => word.poke(value.U) }
        }
        d.io.task.valid.poke(true.B); until("task acceptance")(d.io.task.ready.peek().litToBoolean); tick()
        d.io.task.valid.poke(false.B); zero(capture)
        d.io.opened.ready.poke(true.B); until("patch open")(d.io.opened.valid.peek().litToBoolean); tick()
        d.io.opened.ready.poke(false.B)
        if (linked) {
          val load = d.io.load.get
          val reply = d.io.reply.get
          load.bits.write.poke(true.B)
          for (vertex <- 0 until vertices; (value, component) <- inputPosition.zipWithIndex) {
            load.bits.vertex.poke(vertex.U); load.bits.component.poke(component.U); load.bits.data.poke(value.U)
            load.valid.poke(true.B); until("patch input write")(load.ready.peek().litToBoolean); tick()
            load.valid.poke(false.B)
            until("patch input reply")(reply.valid.peek().litToBoolean)
            reply.bits.result.status.expect(0.U)
            reply.ready.poke(true.B); tick(); reply.ready.poke(false.B)
          }
        }
        d.io.seal.valid.poke(true.B); until("input seal")(d.io.seal.ready.peek().litToBoolean); tick()
        d.io.seal.valid.poke(false.B)
      }
      def finish(status: Int, count: Int): Unit = {
        until("completion")(d.io.completion.valid.peek().litToBoolean)
        d.io.completion.bits.status.expect(status.U)
        d.io.completion.bits.published.expect((if (status == 0) segments else 0).U)
        d.io.evaluationOwned.expect(false.B)
        assert(outputs == count && sampler.pending.isEmpty && sampler.reply.isEmpty)
        groupMemory.foreach(m => assert(m.pending.isEmpty && m.reply.isEmpty))
        d.io.groupBusy.foreach(_.expect(false.B))
        d.io.completion.ready.poke(true.B); tick(); d.io.completion.ready.poke(false.B)
      }
      start(); finish(0, segments)
      for (s <- stages) {
        val stageReads = sampler.seen.filter(r => (r.tag.toInt >> 1) == s.id - 4)
        assert(stageReads.forall(!_.write))
        assert(
          Set(s.root, s.root + 64, s.selected, s.image, s.level)
            .subsetOf(stageReads.map(_.address.toInt).toSet)
        )
        assert(texelMemory.seen.exists(r => r.address == s.texels && !r.write))
        if (buffer) assert(!stageReads.exists(_.address == s.samplerState))
      }
      if (grouped) assert(groupedResults.forall(_ > 0))
      val heldTexel = BigInt(stages.last.texels)
      for (lateFault <- Seq(false, true)) {
        texelMemory.holdResponseAt = Set(heldTexel)
        start()
        until("held TES texel")(
          texelMemory.pending.exists(r => r.address == heldTexel && (grouped || (r.tag.toInt >> 1) == 1))
        )
        allowTrap = true
        d.io.cancel.poke(true.B); tick(); d.io.cancel.poke(false.B)
        for (_ <- 0 until 8) { tick(); d.io.completion.valid.expect(false.B) }
        if (lateFault) texelMemory.faultAt = Set(heldTexel)
        texelMemory.holdResponseAt = Set.empty
        finish(if (lateFault) 2 else 4, segments)
        texelMemory.faultAt = Set.empty
        allowTrap = false
      }
      start(); finish(0, 2 * segments)
      if (buffer)
        info("TESS_BUFFER_TEXTURE_CU originalMesa=true tcsSegments=2 tesTexelIndices=0,1 size=2 samplerReads=0")
    }
  }

  for (uniforms <- Seq(false, true))
    it should s"run actual shared CU control/evaluation with checked-uniform service=$uniforms" in {
      val fullCu = uniforms && sys.props.get("opengpu.tessellationUniformFullCu").contains("1")
      val config =
        if (fullCu) GpuConfig(l2Sets = 8, l2Ways = 2)
        else GpuConfig(lanes = 4, warps = 2, l2Sets = 8, l2Ways = 2)
      simulate(new TessellationSystemHarness(config, uniforms, if (uniforms) 2 else 1)) { d =>
        zero(d.io); d.reset.poke(true.B); d.clock.step(2); d.reset.poke(false.B)
        val sys = d.io.system; sys.graphicsDrained.poke(true.B); sys.graphicsShaderL1Invalidate.ready.poke(true.B)
        d.io.trap.ready.poke(true.B)
        def addUniform(rd: Int, first: Int, second: Int): BigInt =
          vector(0, 1, rd, first) | (BigInt(second) << 20)
        def vectorUniform(rd: Int, block: Int, offset: Int): BigInt =
          (BigInt(7) << 26) | (BigInt(1) << 25) | (BigInt(offset) << 20) |
            (BigInt(block) << 15) | (BigInt(rd) << 7) | 0x2b
        val defaultOffset =
          if (fullCu) Vector(BigInt("00001137", 16), BigInt("ffc10113", 16))
          else Vector(BigInt("00000113", 16))
        val blockOffset =
          if (fullCu) Vector(BigInt("00004137", 16), BigInt("ffc10113", 16), vector(23, 4, 4, 2))
          else Vector(vector(23, 3, 4, 0))
        val blockZero =
          if (fullCu) Vector(vector(23, 3, 2, 0), vector(23, 3, 4, 0), vectorUniform(6, 2, 4), addUniform(3, 3, 6))
          else Vector.empty
        val uniformPrefix = Vector(BigInt("0104f057", 16), BigInt("01f00093", 16)) ++ defaultOffset ++
          Vector(geo(7, 10, 1, 2), vector(23, 4, 5, 10), vector(23, 3, 2, 11)) ++ blockOffset ++
          Vector(vectorUniform(3, 2, 4), addUniform(3, 5, 3)) ++ blockZero
        val originalControl = Vector(
          BigInt("0104f057", 16),
          BigInt("3f800537", 16),
          vector(23, 4, 3, 10),
          vector(23, 3, 2, 0),
          vector(23, 3, 4, 7),
          patch(20, vs1 = 3),
          patch(22, vs1 = 2, vs2 = 4),
          vector(23, 3, 4, 15),
          patch(22, vs1 = 2, vs2 = 4),
          vector(23, 3, 4, 3),
          patch(22, vs1 = 2, vs2 = 4),
          BigInt("0000000b", 16),
          BigInt("30500073", 16)
        )
        val control = if (uniforms) uniformPrefix ++ originalControl.drop(3) else originalControl
        val originalEval = Vector(
          BigInt("00000093", 16),
          BigInt("00000113", 16),
          geo(32, 3, 1, 2),
          BigInt("00000213", 16),
          geo(33, 0, 4, 3),
          BigInt("00300113", 16),
          geo(32, 3, 1, 2),
          BigInt("00100213", 16),
          geo(33, 0, 4, 3),
          geo(35),
          geo(36),
          BigInt("30500073", 16)
        )
        val eval =
          if (uniforms)
            originalEval.take(5) ++ uniformPrefix ++ Vector(
              (BigInt(16) << 26) | (BigInt(1) << 25) | (BigInt(3) << 20) | (BigInt(2) << 12) | (BigInt(3) << 7) | 0x57,
              BigInt("00100213", 16),
              geo(33, 0, 4, 3),
              geo(35),
              geo(36),
              BigInt("30500073", 16)
            )
          else originalEval
        val uniformMemory =
          if (uniforms)
            Some(
              new WindowRecordTest.Memory(
                d.io.uniformMemoryRequest.get.bits,
                d.io.uniformMemoryResponse.get.bits,
                d.io.uniformMemoryRequest.get.valid,
                d.io.uniformMemoryRequest.get.ready,
                d.io.uniformMemoryResponse.get.valid,
                d.io.uniformMemoryResponse.get.ready
              )
            )
          else None
        def put(address: Int, words: Seq[BigInt]): Unit =
          uniformMemory.foreach(m => words.zipWithIndex.foreach { case (v, i) => m.putWord(address + 4 * i, v) })
        val uniformImages =
          Seq((4, 0x3000, 0x4000, 0x10000, 0x4800, 0x19000), (5, 0x5000, 0x6000, 0x20000, 0x6800, 0x29000))
        for ((stage, root, table, data, default, defaultData) <- uniformImages) {
          val blockMask = (1 << 11) | (if (fullCu) 1 else 0)
          val mapLow = if (fullCu) 23 else 0
          val header = Vector[BigInt](
            BigInt("47555203", 16),
            64,
            3,
            7,
            11,
            13,
            stage,
            blockMask,
            mapLow,
            0,
            table,
            table + 1536,
            0,
            default,
            1,
            0
          )
          put(root, header)
          def view(index: Int, base: Int, length: Int) =
            Vector[BigInt](
              BigInt("47554203", 16),
              64,
              3,
              7,
              11,
              13,
              index,
              1 << stage,
              base,
              base + length,
              0,
              base,
              base + length,
              0,
              1,
              0
            )
          val blockBytes = if (fullCu) 16384 else 4096
          put(table, view(0, data, blockBytes))
          put(default, view(31, defaultData, 4096))
          if (fullCu) put(table + 23 * 64, view(23, data + 0xc000, 4096))
          uniformMemory.foreach { memory =>
            val blockValue =
              if (stage == 4) (if (fullCu) "3e800000" else "3f000000")
              else (if (fullCu) "3f800000"
                    else "3fc00000")
            memory.putWord(data + (if (fullCu) blockBytes - 4 else 0), BigInt(blockValue, 16))
            memory.putWord(defaultData + (if (fullCu) 4092 else 0), BigInt("3f000000", 16))
            if (fullCu) memory.putWord(data + 0xc000, BigInt(if (stage == 4) "3e800000" else "3f000000", 16))
          }
        }
        def line(p: Vector[BigInt]): BigInt = p.zipWithIndex.map { case (w, i) => w << (32 * i) }.sum
        val pending = mutable.Queue.empty[(BigInt, BigInt, Int)]; var cycle = 0; var outputs = 0;
        var allowFaultTrap = false
        def tick(): Unit = {
          uniformMemory.foreach(m => { m.drive(); m.capture() })
          sys.memoryRequest.ready.poke((cycle % 3 != 0).B)
          val response = pending.headOption.filter(_._3 <= cycle); sys.memoryResponse.valid.poke(response.nonEmpty.B)
          response.foreach { case (id, data, _) =>
            sys.memoryResponse.bits.transactionId.poke(id.U); sys.memoryResponse.bits.readData.poke(data.U)
          }
          if (response.nonEmpty && sys.memoryResponse.ready.peek().litToBoolean) pending.dequeue()
          if (sys.memoryRequest.valid.peek().litToBoolean && sys.memoryRequest.ready.peek().litToBoolean) {
            val addr = sys.memoryRequest.bits.address.peek().litValue
            val (pc, program) =
              if (addr >= 0x1000 && addr < 0x1800) (BigInt(0x1000), control) else (BigInt(0x2000), eval)
            assert(addr >= pc && addr < pc + program.size * 4 + 64 && (addr - pc) % 64 == 0, s"fetch $addr")
            val offset = ((addr - pc) / 4).toInt
            pending.enqueue(
              (
                sys.memoryRequest.bits.transactionId.peek().litValue,
                line(program.slice(offset, offset + 16)),
                cycle + 3
              )
            )
          }
          if (d.io.trap.valid.peek().litToBoolean) {
            assert(allowFaultTrap, s"unexpected trap at $cycle")
            d.io.trap.bits.taskId.expect(3.U)
          }
          d.io.out.ready.poke((cycle % 4 != 0).B)
          if (d.io.out.valid.peek().litToBoolean && d.io.out.ready.peek().litToBoolean) {
            d.io.out.bits.vertices(0)(0).expect(0.U); d.io.out.bits.vertices(1)(0).expect("h3f800000".U)
            d.io.out.bits.vertices(0)(1).expect((if (uniforms) BigInt("40000000", 16) else BigInt("3f800000", 16)).U);
            d.io.out.bits.vertices(1)(1).expect((if (uniforms) BigInt("40000000", 16) else BigInt("3f800000", 16)).U);
            outputs += 1
          }
          d.clock.step(); cycle += 1
        }
        def until(label: String)(p: => Boolean): Unit = {
          var n = 0; while (!p && n < 50000) { tick(); n += 1 }; assert(p, s"$label timeout at $cycle")
        }
        def bindUniforms(): Unit = if (uniforms) {
          val scope = d.io.task.bits.uniforms
          scope.identity.context.poke(7.U); scope.identity.pass.poke(11.U); scope.identity.generation.poke(13.U)
          scope.control.resources.version.poke(3.U); scope.control.resources.address.poke(0x3000.U)
          scope.evaluation.resources.version.poke(3.U); scope.evaluation.resources.address.poke(0x5000.U)
        }
        val t = d.io.task.bits.patch; val ctl = t.control; ctl.patch.context.taskId.poke(31.U)
        val controlVertices = if (fullCu) 32 else 4
        ctl.patch.context.layout.inputVertices.poke(1.U);
        ctl.patch.context.layout.outputVertices.poke(controlVertices.U)
        ctl.patch.context.layout.patchComponents.poke(1.U); ctl.kernel.kernelPc.poke(0x1000.U)
        for (i <- 0 until 3) {
          ctl.kernel.gridSize(i).poke(1.U); ctl.kernel.localSize(i).poke((if (i == 0) controlVertices else 1).U)
        }
        ctl.bases(0).poke(0.U); ctl.bases(1).poke(config.lanes.U)
        t.commandId.poke(3.U); t.evaluationKernel.kernelPc.poke(0x2000.U); t.outputComponents.poke(2.U)
        t.patchInputCount.poke(1.U); t.patchInputs(0).perPatch.poke(true.B)
        def start(): Unit = {
          bindUniforms()
          d.io.task.valid.poke(true.B); until("task")(d.io.task.ready.peek().litToBoolean); tick();
          d.io.task.valid.poke(false.B)
          if (uniforms) { // Accepted resources must survive caller input changes.
            d.io.task.bits.uniforms.control.resources.address.poke(0xdeac.U)
            d.io.task.bits.uniforms.evaluation.resources.address.poke(0xbeec.U)
            d.io.task.bits.uniforms.identity.context.poke(99.U)
          }
          d.io.opened.ready.poke(true.B); until("open")(d.io.opened.valid.peek().litToBoolean);
          d.io.opened.bits.expect(0.U)
          tick(); d.io.opened.ready.poke(false.B); d.io.seal.valid.poke(true.B);
          until("seal")(d.io.seal.ready.peek().litToBoolean)
          tick(); d.io.seal.valid.poke(false.B)
        }
        def done(status: Int, expectedOutputs: Int): Unit = {
          until("completion")(d.io.completion.valid.peek().litToBoolean); d.io.completion.bits.status.expect(status.U)
          d.io.completion.bits.control.barriers.expect(1.U);
          d.io.completion.bits.published.expect((if (status == 0) 1 else 0).U)
          assert(outputs == expectedOutputs && pending.isEmpty); d.io.evaluationOwned.expect(false.B)
          assert(uniformMemory.forall(m => m.pending.isEmpty && m.reply.isEmpty))
          if (fullCu && status != 0) {
            val held = d.io.completion.bits.peek().litValue
            for (_ <- 0 until 4) {
              tick()
              d.io.completion.valid.expect(true.B)
              assert(d.io.completion.bits.peek().litValue == held)
            }
          }
          d.io.completion.ready.poke(true.B); tick(); d.io.completion.ready.poke(false.B)
        }
        start(); done(0, 1)
        if (fullCu) {
          val observed = uniformMemory.get.seen
          assert(observed.forall(!_.write))
          for ((stage, root, table, data, default, defaultData) <- uniformImages) {
            val addresses = Set(root, table, table + 23 * 64, default, data + 16320, defaultData + 4032, data + 0xc000)
            assert(
              addresses.subsetOf(observed.filter(_.tag == stage - 4).map(_.address.toInt).toSet),
              s"no actual uniform traffic for all stage $stage endpoints"
            )
          }
        }
        val before = uniformMemory.map(_.seen.size).getOrElse(0)
        if (uniforms) uniformMemory.get.beforeRequest = r => {
          if (r.address == 0x5000) uniformMemory.get.holdResponses = true
        }
        start()
        if (uniforms) {
          until("accepted TES uniform root with response held")(
            uniformMemory.get.seen.drop(before).exists(_.address == 0x5000) &&
              (uniformMemory.get.pending.nonEmpty || uniformMemory.get.reply.nonEmpty)
          )
        } else until("evaluation ownership")(d.io.evaluationOwned.peek().litToBoolean)
        allowFaultTrap = true; d.io.cancel.poke(true.B); tick(); d.io.cancel.poke(false.B)
        if (uniforms) {
          for (_ <- 0 until 8) { tick(); d.io.completion.valid.expect(false.B) }
          uniformMemory.get.holdResponses = false; uniformMemory.get.beforeRequest = _ => ()
        }
        done(4, 1); allowFaultTrap = false
        var successfulOutputs = 2
        start(); done(0, successfulOutputs)
        if (fullCu) {
          val memory = uniformMemory.get
          val badTesWords =
            Seq((0x5000 + 6 * 4, 4), (0x5000 + 2 * 4, 2), (0x5000 + 8 * 4, 24), (0x6800 + 7 * 4, 1 << 4))
          def fault(): Unit = {
            allowFaultTrap = true
            start(); done(2, successfulOutputs)
            allowFaultTrap = false
          }
          for ((address, value) <- badTesWords) {
            val previous = memory.word(address)
            memory.putWord(address, value)
            fault()
            memory.putWord(address, previous)
            successfulOutputs += 1
            start(); done(0, successfulOutputs)
          }
          memory.faultAt = Set(BigInt(0x29000 + 4032))
          fault()
          memory.faultAt = Set.empty
          successfulOutputs += 1
          start(); done(0, successfulOutputs)

          val tesRoot = BigInt(0x5000)
          val beforeReset = memory.seen.size
          memory.beforeRequest = request => {
            if (request.tag == 1 && request.address == tesRoot) memory.holdResponses = true
          }
          start()
          until("accepted TES root before reset") {
            memory.pending.exists(request => request.tag == 1 && request.address == tesRoot)
          }
          assert(memory.seen.drop(beforeReset).exists(request => request.tag == 1 && request.address == tesRoot))
          assert(memory.holdResponses && memory.reply.isEmpty)
          d.io.evaluationOwned.expect(true.B)
          d.io.completion.valid.expect(false.B)

          // The system reset also resets both memory transport peers. Their
          // backing bytes survive, while old transaction IDs are retired.
          sys.memoryRequest.ready.poke(false.B)
          sys.memoryResponse.valid.poke(false.B)
          d.io.uniformMemoryRequest.get.ready.poke(false.B)
          d.io.uniformMemoryResponse.get.valid.poke(false.B)
          d.reset.poke(true.B)
          d.clock.step(2)
          cycle += 2
          pending.clear()
          memory.pending.clear()
          memory.held = None
          memory.reply = None
          memory.holdResponses = false
          memory.beforeRequest = _ => ()
          d.reset.poke(false.B)
          val afterReset = memory.seen.size
          for (_ <- 0 until 8) {
            d.io.evaluationOwned.expect(false.B)
            d.io.completion.valid.expect(false.B)
            d.io.out.valid.expect(false.B)
            tick()
          }
          assert(memory.seen.size == afterReset && outputs == successfulOutputs)
          successfulOutputs += 1
          start(); done(0, successfulOutputs)
          assert(memory.seen.drop(afterReset).exists(request => request.tag == 1 && request.address == tesRoot))
          info(
            s"P15_ISOLINE_FLASHSIM cus=2 lanes=${config.lanes} warps=${config.warps} controlVertices=$controlVertices " +
              s"healthy=$successfulOutputs cancelled=1 faulted=${badTesWords.size + 1} resetWithHeldTesRead=true"
          )
        }
      }
    }
}
