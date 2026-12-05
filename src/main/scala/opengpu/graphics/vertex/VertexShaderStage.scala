package opengpu.graphics

import chisel3._
import chisel3.util._
import opengpu.config.{CachePolicy, GpuConfig}
import opengpu.core.memory.{ComputeMemoryRequest, ComputeMemoryResponse, L2SramArray}
import opengpu.system.{SharedCuGraphicsPort, SharedCuShaderConfig}
import opengpu.util.{BlockPrefixAdder, CarrySaveAccumulator}

case class VertexShaderStageConfig(
    input: VertexInputFetchConfig = VertexInputFetchConfig(),
    varyings: Int = 16,
    postTransformEntries: Int = 0,
    clipPolygonCoverage: Boolean = false
) {
  require(varyings >= 1 && varyings <= 16)
  require(
    postTransformEntries == 0 || (postTransformEntries >= 2 && postTransformEntries <= 32 && isPow2(
      postTransformEntries
    ))
  )
  val outputWords: Int = 5 + 4 * varyings
  def prefixBytes(capacity: Int, attributes: Int, varyingSlots: Int, version: Int = 1): Int =
    (4 * attributes + 3 + 4 + 4 * varyingSlots + (if (version == 2) 1 else 0)) * capacity * 4
}
class VertexShaderSampler extends Bundle {
  val format = UInt(PixelFormat.width.W); val base = UInt(32.W)
  val texWidth = UInt(14.W); val texHeight = UInt(14.W); val clamp = Bool()
  val maxLevel = UInt(4.W); val minLevel = UInt(4.W); val bias = SInt(5.W)

  /** 0 retains unsigned legacy clamp; 1 selects explicit per-axis policy. */
  val policyVersion = UInt(2.W); val wrapU = UInt(2.W); val wrapV = UInt(2.W); val signedCoordinates = Bool()
}
object VertexShaderSampler {
  def legal(s: VertexShaderSampler): Bool =
    (s.policyVersion === 0.U && s.wrapU === 0.U && s.wrapV === 0.U && !s.signedCoordinates) ||
      (s.policyVersion === 1.U && s.wrapU <= 2.U && s.wrapV <= 2.U && !s.clamp && s.format <= PixelFormat.bgrx.U)
  def coordinatePolicy(s: VertexShaderSampler): TextureCoordinatePolicy = {
    val p = Wire(new TextureCoordinatePolicy)
    p.wrapU := Mux(s.policyVersion === 1.U, s.wrapU, Mux(s.clamp, 1.U, 0.U))
    p.wrapV := Mux(s.policyVersion === 1.U, s.wrapV, Mux(s.clamp, 1.U, 0.U))
    p.signed := s.policyVersion === 1.U && s.signedCoordinates
    when(!legal(s)) { p.wrapU := 3.U }
    p
  }
}

/** Internal shader ABI version 1. With S=4*physical-CU-thread-capacity: inputs are 4*attributeSlots SoA arrays, then
  * vertexId/instanceId/baseInstance; outputs are four FP32 clip-position arrays, then 4*varyingSlots raw arrays.
  * Uniforms begin after that prefix. Disabled varying components export zero. The kernel retains x1/x8/x9's existing
  * kernarg/local-base/capacity ABI. Version2 appends one FP32 point-size output after varying arrays; its uniform
  * prefix includes that array. Version1 and the legacy ABI keep their existing array positions.
  */
class VertexShaderDraw(p: VertexShaderStageConfig) extends Bundle {
  val version = UInt(8.W)
  val input = new VertexInputDraw(p.input)
  val shaderPc = UInt(32.W)
  val scratch = new VertexInputView
  val attributeSlots = UInt(5.W); val varyingSlots = UInt(5.W)
  val varyingMask = UInt((4 * p.varyings).W)
  val sampler = new VertexShaderSampler
  val resources = new ShaderTextureResources
  val uniforms = new ShaderUniformResources

  /** Opt-in promise: outputs depend only on vertex/instance inputs and pinned draw resources; no externally visible
    * shader effects or batch dependence.
    */
  val reuseOutputs = Bool()
}
object VertexShaderDescriptor {

  /** prefixEnd is supplied by the stage's existing prefix adder or by the metadata scanner. No resources or shader
    * instructions are fetched here.
    */
  def errors(
      draw: VertexShaderDraw,
      p: VertexShaderStageConfig,
      config: GpuConfig,
      prefixEnd: UInt,
      imageInvalid: Bool = false.B
  ): (Bool, Bool) = {
    val work = draw.input.count =/= 0.U && draw.input.instances =/= 0.U
    val s = draw.scratch
    val view = VertexInputDescriptor.validView(s) && s.base(5, 0) === 0.U
    val fields = !imageInvalid && (!draw.reuseOutputs || (p.postTransformEntries > 0).B) &&
      ShaderTextureResources.legal(draw.resources) && ShaderUniformResources.legal(draw.uniforms) &&
      VertexShaderSampler.legal(
        draw.sampler
      ) && draw.attributeSlots <= p.input.attributes.U && draw.varyingSlots <= p.varyings.U &&
      !(draw.varyingMask >> (draw.varyingSlots << 2)).orR &&
      draw.input.attributes.zipWithIndex.map { case (a, i) => !a.enabled || i.U < draw.attributeSlots }.reduce(_ && _)
    def overlap(v: VertexInputView): Bool = s.base < v.limit && prefixEnd > v.base
    val aliases = (0 until p.input.bindings)
      .map { i =>
        val used = draw.input.attributes.map(a => a.enabled && a.bindingIndex === i.U).reduce(_ || _)
        used && overlap(draw.input.bindings(i))
      }
      .reduce(_ || _) || (draw.input.indexFormat =/= 0.U && overlap(draw.input.indices))
    val sharedAlias =
      s.base < (config.sharedMemoryBase + config.sharedMemoryBytes).U && prefixEnd > config.sharedMemoryBase.U
    val invalid = (draw.version =/= 1.U && draw.version =/= 2.U) || !fields ||
      (work && (!view || draw.shaderPc === 0.U || draw.shaderPc(1, 0) =/= 0.U || aliases || sharedAlias))
    val bounds = work && (prefixEnd > s.limit || prefixEnd > (BigInt(1) << 32).U ||
      ((prefixEnd + 63.U) & (~63.U(34.W))) > s.allocationLimit)
    (invalid, bounds)
  }
}
class ShadedVertexRecord(p: VertexShaderStageConfig) extends Bundle {
  val identity = new GraphicsWorkIdentity
  val ordinal = UInt(32.W); val vertexId = UInt(32.W)
  val instanceId = UInt(32.W); val baseInstance = UInt(32.W)
  val restart = Bool()
  val pointSize = UInt(32.W); val pointSizeWritten = Bool()
  val position = Vec(4, UInt(32.W))
  val varyings = Vec(p.varyings, Vec(4, UInt(32.W)))
}
object VertexShaderStatus {
  val shaderFault = 5
}
class VertexShaderCompletion extends Bundle {
  val identity = new GraphicsWorkIdentity
  val status = UInt(3.W)
  val faultAddress = UInt(32.W)
  val input = new VertexInputCompletion
  val vertices = UInt(64.W); val restarts = UInt(64.W); val batches = UInt(64.W)
  val localBatches = UInt(64.W); val spilledBatches = UInt(64.W)
  val stagingWriteBytes = UInt(64.W); val stagingReadBytes = UInt(64.W)
  val maxLocalX = UInt(16.W)
}

/** Ordered generic vertex execution on an enclosing shared CU pool. A batch's scratch/payload reservation survives
  * every exported vertex. Restart tokens flush older work and remain in stream order. Metadata and a transposed
  * sixteen-vertex readback window use synchronous single-port SRAMs. Input records stay in the fetcher's private slot
  * until all their words have been captured by the sixteen-vertex input coalescer. Every coalesced write must
  * acknowledge before the batch can invalidate or launch. Full-interface/full-capacity payloads may exceed 64 KiB and
  * spill explicitly.
  */
class VertexShaderStage(
    config: GpuConfig = GpuConfig(),
    p: VertexShaderStageConfig = VertexShaderStageConfig(),
    shared: SharedCuShaderConfig = SharedCuShaderConfig(4),
    useSramBlackBoxes: Boolean = false,
    payload: Option[ShaderPayloadConfig] = None,
    payloadOwner: Int = 0,
    groupedTexture: Boolean = false,
    imageAvailable: Boolean = false,
    drawSlices: Boolean = false,
    checkedTextures: Boolean = false
) extends Module {
  require(config.xLen == 32 && config.lanes >= 4 && config.lanes % 4 == 0)
  private val capacity = config.lanes * config.warps
  require(capacity <= 255)
  private val stride = capacity * 4
  private val countWidth = log2Ceil(capacity + 1)
  private val metaDepth = 1 << log2Ceil(capacity)
  private val cacheDepth = 1 << log2Ceil(p.outputWords)
  private val cacheAddressWidth = log2Ceil(cacheDepth)
  private val metaAddressWidth = log2Ceil(metaDepth)
  private val sharedConfig = shared
  private val payloadConfig = payload
  val io = IO(new Bundle {
    val grouped = if (groupedTexture) Some(new NativeRgba8TextureClientIO) else None
    val draw = Flipped(Decoupled(new VertexShaderDraw(p)))
    val stageTextures = Option.when(checkedTextures)(Input(new SixStageTextureStageResources))
    val slice = if (drawSlices) Some(Input(new VertexInputSlice)) else None
    val out = Decoupled(new ShadedVertexRecord(p))
    val completion = Decoupled(new VertexShaderCompletion)
    val shared = Flipped(
      new SharedCuGraphicsPort(
        config,
        sharedConfig.taskIdWidth,
        sharedConfig.numComputeUnits,
        imageAvailable = imageAvailable
      )
    )
    val imageTask = if (imageAvailable) Some(Input(new ShaderImageTask)) else None
    val payload = payloadConfig.map(q => new FragmentPayloadPort(config, q))
    val memoryRequest = Decoupled(new ComputeMemoryRequest(config, 64, 4))
    val memoryResponse = Flipped(Decoupled(new ComputeMemoryResponse(64, 4)))
    val cancel = Input(Bool()); val busy = Output(Bool())
  })
  private val input = Module(new VertexInputFetcher(config, p.input, drawSlices = drawSlices))
  if (drawSlices) {
    val slice = Reg(new VertexInputSlice)
    when(io.draw.fire) { slice := io.slice.get }
    input.io.slice.get := slice
  }
  private val shader = Module(
    new KernelShaderStage(
      config,
      true,
      Some(shared.copy(shaderPayload = None)),
      nativeResources = true,
      nativeUniforms = true,
      imageStage = if (imageAvailable) Some(GraphicsStage.vertex) else None
    )
  )
  private val imageCapture = if (imageAvailable) Some(Module(new GraphicsImageDrawCapture)) else None
  imageCapture.foreach { c =>
    c.io.capture := io.draw.fire; c.io.task := io.imageTask.get
    c.io.identity := io.draw.bits.input.identity; c.io.sideEffectFree := io.draw.bits.reuseOutputs
    shader.io.imageTask.get := c.io.captured
  }
  private val texture = Module(
    new NativeShaderTextureUnit(
      config,
      stage = 0,
      groupedTexture = groupedTexture,
      uniformAvailable = true,
      sixStageTexture = checkedTextures
    )
  )
  private val capturedTextures = io.stageTextures.map(stage => RegEnable(stage, io.draw.fire))
  if (groupedTexture) { io.grouped.get <> texture.io.grouped.get }
  private val transport = payload.map(q => Module(new FragmentPayloadTransport(config, q, payloadOwner, 1)))
  private val metadata = Module(new L2SramArray(metaDepth, 128, useSramBlackBoxes))
  private val cache = Module(new L2SramArray(cacheDepth, 512, useSramBlackBoxes))
  private val inputCoalescer = Module(new VertexInputCoalescer(capacity, 4 * p.input.attributes + 3, useSramBlackBoxes))
  io.shared <> shader.io.shared.get
  shader.io.instructionSatp := 0.U; shader.io.vectorSatp := 0.U
  shader.io.instructionTlbFlush := 0.U.asTypeOf(shader.io.instructionTlbFlush)
  shader.io.vectorTlbFlush := 0.U.asTypeOf(shader.io.vectorTlbFlush)
  shader.io.memoryRequest.ready := true.B; shader.io.memoryResponse.valid := false.B
  shader.io.memoryResponse.bits := 0.U.asTypeOf(shader.io.memoryResponse.bits)
  shader.io.globalAtomicRequest.ready := true.B; shader.io.globalAtomicResponse.valid := false.B
  shader.io.globalAtomicResponse.bits := 0.U.asTypeOf(shader.io.globalAtomicResponse.bits)
  shader.io.simtBranch.valid := false.B; shader.io.simtBranch.bits := 0.U.asTypeOf(shader.io.simtBranch.bits)

  private val states = Enum(31)
  private val Seq(
    idle,
    validate,
    collect,
    allocate,
    writeInput,
    waitInput,
    commitInput,
    clearOutput,
    waitClear,
    invalidate,
    waitLaunch,
    waitKernel,
    cacheSlice,
    waitCacheFirst,
    cacheSecond,
    waitCacheSecond,
    metaRead,
    metaReply,
    gather,
    gatherReply
  ) = states.take(20)
  private val Seq(
    emitVertex,
    emitRestart,
    release,
    waitRelease,
    drain,
    finish,
    complete,
    reuseRequest,
    reuseReply,
    emitCached,
    startInputFlush
  ) = states.drop(20)
  private val reuse =
    if (p.postTransformEntries > 0)
      Some(Module(new PostTransformVertexCache(p, p.postTransformEntries, useSramBlackBoxes)))
    else None
  private val reuseChecked = RegInit(false.B); private val reuseHit = RegInit(false.B)
  private val reuseValue = Reg(new VertexShaderOutputs(p))
  private val reuseBusy = reuse.map(_.io.busy).getOrElse(false.B)
  private val phase = RegInit(idle)
  private val draw = Reg(new VertexShaderDraw(p))
  private val result = Reg(new VertexShaderCompletion)
  private val record = Reg(new ShadedVertexRecord(p))
  private val inputResult = Reg(new VertexInputCompletion)
  private val status = RegInit(0.U(3.W)); private val faultAddress = Reg(UInt(32.W))
  private val externalCancel = io.cancel || io.payload.map(_.cancel).getOrElse(false.B)
  private val inputOffered = RegInit(false.B); private val inputStarted = RegInit(false.B);
  private val inputDone = RegInit(false.B)
  private val allocationOffered = RegInit(false.B); private val allocationStarted = RegInit(false.B)
  private val allocationPrepared = RegInit(false.B); private val resident = RegInit(false.B)
  private val leaseActive = RegInit(false.B); private val finishOffered = RegInit(false.B);
  private val finishStarted = RegInit(false.B)
  private val invalidateOffered = RegInit(false.B); private val invalidatePending = RegInit(false.B)
  private val launchOffered = RegInit(false.B); private val kernelActive = RegInit(false.B);
  private val kernelDone = RegInit(false.B)
  private val outputValid = RegInit(false.B)
  private val inputWords = Reg(UInt(7.W)); private val outputWords = Reg(UInt(7.W))
  private val inputBytes = Reg(UInt(32.W)); private val prefixBytes = Reg(UInt(32.W))
  private val payloadContext = Reg(UInt(32.W))
  private val count = RegInit(0.U(countWidth.W)); private val field = RegInit(0.U(7.W))
  private val bufferedInputs = RegInit(0.U(5.W)); private val inputFlushDone = RegInit(false.B)
  private val clearLine = Reg(UInt(32.W))
  private val chunk = RegInit(0.U(countWidth.W)); private val emitIndex = RegInit(0.U(countWidth.W))
  private val slice = RegInit(0.U(cacheAddressWidth.W))
  private val firstPart = Reg(UInt(512.W)); private val firstShift = Reg(UInt(9.W))
  private val secondBytes = Reg(UInt(7.W)); private val secondLine = Reg(UInt(32.W))
  private val memOffered = RegInit(false.B); private val memPending = RegInit(false.B)
  private val memRequest = Reg(new ComputeMemoryRequest(config, 64, 1))
  private val vertexCount = Module(new CarrySaveAccumulator(64, prefixValue = true))
  private val restartCount = Module(new CarrySaveAccumulator(64, prefixValue = true))
  private val vertices = vertexCount.io.value; private val restarts = restartCount.io.value
  private val batchCount = Module(new CarrySaveAccumulator(64, prefixValue = true))
  private val localBatchCount = Module(new CarrySaveAccumulator(64, prefixValue = true))
  private val spilledBatchCount = Module(new CarrySaveAccumulator(64, prefixValue = true))
  private val batches = batchCount.io.value; private val localBatches = localBatchCount.io.value
  private val spilledBatches = spilledBatchCount.io.value
  private val writtenBytes = Module(new CarrySaveAccumulator(64, prefixValue = true))
  private val fetchedBytes = Module(new CarrySaveAccumulator(64, prefixValue = true))
  private val writeBytes = writtenBytes.io.value; private val readBytes = fetchedBytes.io.value
  private val maxLocalX = RegInit(0.U(16.W))
  private val active = phase =/= idle && phase =/= complete
  private val stageRequest = Wire(Decoupled(new ComputeMemoryRequest(config, 64, 1)))
  private val stageResponse = Wire(Decoupled(new ComputeMemoryResponse(64, 1)))
  private val fallbackRequest = Wire(Decoupled(new ComputeMemoryRequest(config, 64, 1)))
  private val fallbackResponse = Wire(Decoupled(new ComputeMemoryResponse(64, 1)))
  stageRequest.valid := memOffered; stageRequest.bits := memRequest
  stageResponse.ready := memPending
  // Count actual handshakes with bitwise feedback; only observation propagates
  // carries. Clear retains priority over a coincident transfer on draw admission.
  writtenBytes.io.clear := phase === idle && io.draw.fire; fetchedBytes.io.clear := writtenBytes.io.clear
  Seq(vertexCount, restartCount, batchCount, localBatchCount, spilledBatchCount).foreach(
    _.io.clear := writtenBytes.io.clear
  )
  vertexCount.io.addend := (io.out.fire && !record.restart).asUInt
  restartCount.io.addend := (io.out.fire && record.restart).asUInt
  // Admission readiness must not feed a 64-bit increment chain. Observation
  // stays combinational, so completion sees the same accepted-launch count.
  private val batchAccepted = shader.io.launch.valid && shader.io.launch.ready
  batchCount.io.addend := batchAccepted.asUInt
  localBatchCount.io.addend := (batchAccepted && resident).asUInt
  spilledBatchCount.io.addend := (if (payload.nonEmpty) batchAccepted && !resident else false.B).asUInt
  private val transferredBytes = PopCount(memRequest.byteMask)
  writtenBytes.io.addend := Mux(stageRequest.fire && memRequest.isWrite, transferredBytes, 0.U)
  fetchedBytes.io.addend := Mux(stageRequest.fire && !memRequest.isWrite, transferredBytes, 0.U)
  when(stageRequest.fire) { memOffered := false.B; memPending := true.B }
  when(stageResponse.fire) { memPending := false.B }
  private val allocationFault = WireDefault(false.B); private val releaseFault = WireDefault(false.B)
  transport match {
    case Some(t) =>
      t.io.stageRequest <> stageRequest; stageResponse <> t.io.stageResponse
      fallbackRequest <> t.io.memoryRequest; t.io.memoryResponse <> fallbackResponse
      val port = io.payload.get
      port.control <> t.io.pool.control; port.controlResponse <> t.io.pool.controlResponse
      port.request <> t.io.pool.request; port.response <> t.io.pool.response; port.task := t.io.pool.task
      t.io.pool.context := payloadContext
      t.io.begin.valid := allocationOffered; t.io.begin.bits.base := draw.scratch.base
      t.io.begin.bits.bytes := prefixBytes; t.io.begin.bits.context := payloadContext
      when(t.io.begin.fire) { allocationOffered := false.B; allocationStarted := true.B }
      t.io.prepared.ready := allocationStarted && !allocationPrepared
      allocationFault := t.io.prepared.valid && t.io.prepared.bits.fault
      when(t.io.prepared.fire) {
        allocationPrepared := true.B; resident := t.io.prepared.bits.resident; leaseActive := true.B
      }
      t.io.finish.valid := finishOffered; t.io.finish.bits := status =/= 0.U
      when(t.io.finish.fire) { finishOffered := false.B; finishStarted := true.B }
      t.io.done.ready := finishStarted
      releaseFault := t.io.done.valid && t.io.done.bits
    case None =>
      fallbackRequest <> stageRequest; stageResponse <> fallbackResponse
  }

  private val memoryArbiter = Module(new RRArbiter(new ComputeMemoryRequest(config, 64, 4), 3))
  private val memoryQueue = Module(new Queue(new ComputeMemoryRequest(config, 64, 4), 1))
  private val sources = Seq(input.io.memoryRequest, fallbackRequest, texture.io.memoryRequest)
  for (i <- 0 until 3) {
    memoryArbiter.io.in(i).valid := sources(i).valid; memoryArbiter.io.in(i).bits := sources(i).bits
    memoryArbiter.io.in(i).bits.transactionId := (if (i == 2) 2.U + sources(i).bits.transactionId else i.U)
    sources(i).ready := memoryArbiter.io.in(i).ready
  }
  memoryQueue.io.enq <> memoryArbiter.io.out; io.memoryRequest <> memoryQueue.io.deq
  private val memoryReplies = Module(new VertexMemoryResponseRouter)
  memoryReplies.io.in <> io.memoryResponse
  input.io.memoryResponse <> memoryReplies.io.inputResponse
  fallbackResponse <> memoryReplies.io.stagingResponse
  texture.io.memoryResponse <> memoryReplies.io.textureResponse

  private val texturePending = RegInit(0.U(3.W));
  private val textureInstructions = RegInit(0.U((if (groupedTexture) math.max(1, log2Ceil(config.warps + 1)) else 3).W))
  private val textureRequestFire = texture.io.memoryRequest.fire
  private val textureResponseFire = texture.io.memoryResponse.fire
  texturePending := texturePending + textureRequestFire.asUInt - textureResponseFire.asUInt
  texture.io.in <> shader.io.texSample; texture.io.vectorIn <> shader.io.vectorTexSample
  private val dropTexture =
    shader.io.completion.valid && (status =/= 0.U || externalCancel || !shader.io.completion.bits.success)
  shader.io.texWriteback.valid := texture.io.commit.valid && !dropTexture;
  shader.io.texWriteback.bits := texture.io.commit.bits
  shader.io.vectorTexWriteback.valid := texture.io.vectorCommit.valid && !dropTexture;
  shader.io.vectorTexWriteback.bits := texture.io.vectorCommit.bits
  texture.io.commit.ready := dropTexture || shader.io.texWriteback.ready
  texture.io.vectorCommit.ready := dropTexture || shader.io.vectorTexWriteback.ready
  private val textureStarts = PopCount(Seq(texture.io.in.fire, texture.io.vectorIn.fire))
  private val textureEnds = PopCount(Seq(texture.io.commit.fire, texture.io.vectorCommit.fire))
  textureInstructions := textureInstructions + textureStarts - textureEnds
  assert(textureEnds <= textureInstructions + textureStarts, "vertex texture completion must retain its instruction")
  texture.io.resources := capturedTextures.map(_.resources).getOrElse(draw.resources)
  capturedTextures.foreach(stage => texture.io.bindingMap.get := stage.bindingMap)
  texture.io.identity := draw.input.identity
  texture.io.uniforms.get := draw.uniforms; texture.io.privateBase.get := draw.scratch.base
  texture.io.privateLimit.get := draw.scratch.base +& prefixBytes
  texture.io.clearParameters := (shader.io.launch.valid && shader.io.launch.ready) ||
    (checkedTextures.B && io.draw.fire)
  texture.io.cancel := externalCancel || status =/= 0.U; texture.io.invalidate := io.draw.fire
  texture.io.texFormat := draw.sampler.format; texture.io.texBase := draw.sampler.base
  texture.io.texWidth := draw.sampler.texWidth; texture.io.texHeight := draw.sampler.texHeight
  texture.io.wrapClamp := draw.sampler.clamp; texture.io.texMaxLevel := draw.sampler.maxLevel
  texture.io.minLevel := draw.sampler.minLevel; texture.io.lodBias := draw.sampler.bias
  texture.io.coordinatePolicy := VertexShaderSampler.coordinatePolicy(draw.sampler)
  private val coordinateFault = texture.io.coordinateFault && (texture.io.commit.valid || texture.io.vectorCommit.valid)
  // Every texture memory offer belongs to a previously accepted instruction.
  // Its instruction debt already prevents completion, including before the
  // external request handshake. Rechecking the deep sampler offer cone here
  // needlessly feeds it back into CU completion and the entire stage's stop.
  when(texture.io.memoryRequest.valid) {
    assert(textureInstructions =/= 0.U, "vertex texture memory offer lost its accepted instruction owner")
  }
  private val textureDrained = texturePending === 0.U && textureInstructions === 0.U &&
    !shader.io.texSample.valid && !shader.io.vectorTexSample.valid
  shader.io.trap.ready := true.B
  shader.io.completion.ready := kernelActive && textureDrained
  private val shaderFault = shader.io.trap.valid || (shader.io.completion.valid && !shader.io.completion.bits.success)
  private val inputFault = input.io.completion.valid && input.io.completion.bits.status =/= 0.U
  private val dataFault = stageResponse.valid && stageResponse.bits.fault
  private val textureFault = texture.io.responseFault || texture.io.hardFault.getOrElse(false.B)
  private val stop =
    status =/= 0.U || externalCancel || inputFault || dataFault || textureFault || coordinateFault || shaderFault || allocationFault || releaseFault
  transport.foreach(_.io.pool.cancel := stop)
  input.io.cancel := stop && inputStarted
  input.io.draw.valid := inputOffered; input.io.draw.bits := draw.input
  when(input.io.draw.fire) { inputOffered := false.B; inputStarted := true.B }
  input.io.completion.ready := inputStarted && !inputDone
  when(input.io.completion.fire) { inputDone := true.B; inputResult := input.io.completion.bits }
  input.io.out.ready := stop && inputStarted
  shader.io.launch.valid := launchOffered; shader.io.launch.kernelPc := draw.shaderPc
  shader.io.launch.kernargAddress := draw.scratch.base; shader.io.launch.localX := count
  shader.io.launch.localY := 1.U; shader.io.launch.localZ := 1.U
  shader.io.launch.gridX := 1.U; shader.io.launch.gridY := 1.U; shader.io.launch.gridZ := 1.U
  when(shader.io.launch.valid && shader.io.launch.ready) {
    launchOffered := false.B; kernelActive := true.B; kernelDone := false.B
    when(count > maxLocalX) { maxLocalX := count }
  }
  when(shader.io.completion.fire) { kernelActive := false.B; kernelDone := true.B }
  shader.io.l1Invalidate.valid := invalidateOffered
  shader.io.l1Invalidate.bits.lineAddress := opengpu.core.memory.CacheLineInvalidate.allLinesAddress(config)
  when(shader.io.l1Invalidate.fire) { invalidateOffered := false.B; invalidatePending := true.B }
  shader.io.l1InvalidateDone.ready := invalidatePending
  when(shader.io.l1InvalidateDone.fire) {
    invalidatePending := false.B
    assert(
      shader.io.l1InvalidateDone.bits.lineAddress === opengpu.core.memory.CacheLineInvalidate.allLinesAddress(config)
    )
  }

  io.draw.ready := phase === idle && !externalCancel; io.busy := phase =/= idle
  // Reserve the idle fill port before offering an export. Once offered, valid
  // never depends on cache readiness; stop retains only already offered data.
  private val reuseUpdateReady = reuse.map(c => !draw.reuseOutputs || c.io.update.ready).getOrElse(true.B)
  io.out.valid := outputValid
  io.out.bits := record
  reuse.foreach { c =>
    c.io.clear := io.draw.fire
    c.io.lookup.valid := phase === reuseRequest && !stop
    c.io.lookup.bits.vertexId := input.io.out.bits.vertexId
    c.io.lookup.bits.instanceId := input.io.out.bits.instanceId;
    c.io.lookup.bits.baseInstance := input.io.out.bits.baseInstance
    c.io.result.ready := phase === reuseReply || stop
    c.io.update.valid := io.out.fire && phase === emitVertex && draw.reuseOutputs && !stop
    c.io.update.bits := record
    when(io.out.valid && phase === emitVertex && draw.reuseOutputs && !stop) {
      assert(c.io.update.ready, "offered shader output must retain its cache fill port")
    }
  }
  io.completion.valid := phase === complete; io.completion.bits := result
  when(io.out.fire) { outputValid := false.B }
  private def fail(code: UInt, address: UInt): Unit = {
    when(status === 0.U && !externalCancel) { status := code; faultAddress := address }
  }
  private def mask(offset: UInt, bytes: UInt): UInt = ((~0.U(64.W)) >> (64.U(7.W) - bytes)) << offset
  private def issue(address: UInt, write: Boolean, data: UInt, byteMask: UInt): Unit = {
    memRequest := 0.U.asTypeOf(memRequest); memRequest.address := address
    memRequest.isWrite := write.B; memRequest.writeData := data; memRequest.byteMask := byteMask
    memRequest.sizeLog2 := 6.U; memRequest.cachePolicy := CachePolicy.uncached; memOffered := true.B
  }
  private val outputStartSum = Module(new BlockPrefixAdder(32))
  outputStartSum.io.a := draw.scratch.base; outputStartSum.io.b := inputBytes; outputStartSum.io.carryIn := false.B
  private val outputStart = outputStartSum.io.sum(31, 0)
  private val prefixEndSum = Module(new BlockPrefixAdder(32))
  prefixEndSum.io.a := draw.scratch.base; prefixEndSum.io.b := prefixBytes; prefixEndSum.io.carryIn := false.B
  private val prefixEnd = prefixEndSum.io.sum
  private val clearLines = Module(new VertexShaderClearLines)
  clearLines.io.base := draw.scratch.base; clearLines.io.startBytes := inputBytes; clearLines.io.endBytes := prefixBytes
  private val clearNextSum = Module(new BlockPrefixAdder(32))
  clearNextSum.io.a := clearLine; clearNextSum.io.b := 64.U; clearNextSum.io.carryIn := false.B
  private val clearFirst = clearLines.io.first
  private val clearLast = clearLines.io.last
  private val clearLow = (~0.U(64.W)) << outputStart(5, 0)
  private val clearHigh = Mux(prefixEnd(5, 0) === 0.U, ~0.U(64.W), (~0.U(64.W)) >> (64.U - prefixEnd(5, 0)))
  private val clearMask =
    Mux(clearLine === clearFirst, clearLow, ~0.U(64.W)) & Mux(clearLine === clearLast, clearHigh, ~0.U(64.W))
  private val inputData = WireDefault(0.U(32.W))
  for (a <- 0 until p.input.attributes; c <- 0 until 4) when(field === (a * 4 + c).U) {
    inputData := input.io.out.bits.values(a)(c)
  }
  when(field === (inputWords - 3.U)) { inputData := input.io.out.bits.vertexId }
  when(field === (inputWords - 2.U)) { inputData := input.io.out.bits.instanceId }
  when(field === (inputWords - 1.U)) { inputData := input.io.out.bits.baseInstance }
  inputCoalescer.io.cancel := stop
  inputCoalescer.io.store.valid := phase === writeInput && !stop
  inputCoalescer.io.store.bits.vertex := count.pad(4)(3, 0)
  inputCoalescer.io.store.bits.field := field; inputCoalescer.io.store.bits.data := inputData
  inputCoalescer.io.flush.valid := phase === startInputFlush && !stop
  inputCoalescer.io.flush.bits.base := draw.scratch.base + ((count - bufferedInputs) << 2)
  inputCoalescer.io.flush.bits.vertices := bufferedInputs; inputCoalescer.io.flush.bits.inputWords := inputWords
  inputCoalescer.io.out.ready := phase === waitInput && !memOffered && !memPending && !stop
  when(inputCoalescer.io.done) { inputFlushDone := true.B }
  when(inputCoalescer.io.flush.valid) {
    assert(bufferedInputs =/= 0.U && count >= bufferedInputs, "vertex input flush lost its buffered group")
  }
  private val pointSizeSlice = 4.U + (draw.varyingSlots << 2)
  private val requested =
    (draw.version === 2.U && slice === pointSizeSlice) || slice < 4.U || ((draw.varyingMask >> (slice - 4.U))(
      0
    ) && slice < outputWords)
  private val chunkCount = Mux(count - chunk > 16.U, 16.U, count - chunk)
  private val chunkBytes = chunkCount << 2
  private val cacheAddress = outputStart + slice * stride.U + (chunk << 2)
  private val cacheLine = Cat(cacheAddress(31, 6), 0.U(6.W))
  private val firstBytes = Mux(chunkBytes > 64.U - cacheAddress(5, 0), 64.U - cacheAddress(5, 0), chunkBytes)
  private val inputIdentity = input.io.out.bits
  metadata.io.writeEnable := false.B; metadata.io.writeAddress := count(metaAddressWidth - 1, 0)
  metadata.io.writeData := Cat(
    inputIdentity.baseInstance,
    inputIdentity.instanceId,
    inputIdentity.vertexId,
    inputIdentity.ordinal
  )
  metadata.io.readEnable := phase === metaRead && !stop; metadata.io.readAddress := emitIndex(metaAddressWidth - 1, 0)
  cache.io.writeEnable := false.B; cache.io.writeAddress := slice; cache.io.writeData := 0.U
  cache.io.readEnable := phase === gather && requested && !stop; cache.io.readAddress := slice
  private def nextSlice(): Unit = {
    when(slice === outputWords - 1.U) { emitIndex := chunk; phase := metaRead }
      .otherwise { slice := slice + 1.U; phase := cacheSlice }
  }
  private def recordMetadata(value: UInt): Unit = {
    record := 0.U.asTypeOf(record); record.identity := draw.input.identity;
    record.pointSizeWritten := draw.version === 2.U
    record.ordinal := value(31, 0); record.vertexId := value(63, 32)
    record.instanceId := value(95, 64); record.baseInstance := value(127, 96)
  }
  private val memoryDrained = !memOffered && !memPending && !memoryQueue.io.deq.valid && !memoryReplies.io.busy
  when(phase === complete) { assert(!memoryReplies.io.busy, "vertex completion abandoned an accepted memory reply") }
  private val controlsDrained = !inputOffered && (!inputStarted || inputDone) &&
    !allocationOffered && (!allocationStarted || allocationPrepared) &&
    !invalidateOffered && !invalidatePending && !launchOffered && !kernelActive && textureDrained && !reuseBusy
  private def prepareBatch(): Unit = {
    when(bufferedInputs =/= 0.U) { phase := startInputFlush }
      .otherwise { clearLine := clearFirst; phase := Mux(resident, invalidate, clearOutput) }
  }

  when(
    !stop || phase === idle || phase === drain || phase === release || phase === waitRelease || phase === finish || phase === complete
  ) {
    switch(phase) {
      is(idle) {
        when(io.draw.fire) {
          draw := io.draw.bits; status := 0.U; faultAddress := 0.U; count := 0.U; outputValid := false.B
          bufferedInputs := 0.U; inputFlushDone := false.B
          reuseChecked := false.B; reuseHit := false.B
          inputStarted := false.B; inputDone := false.B; inputResult := 0.U.asTypeOf(inputResult);
          inputResult.identity := io.draw.bits.input.identity
          maxLocalX := 0.U
          val in = (io.draw.bits.attributeSlots << 2) + 3.U;
          val out = (io.draw.bits.varyingSlots << 2) + 4.U + (io.draw.bits.version === 2.U).asUInt
          inputWords := in; outputWords := out; inputBytes := in * stride.U; prefixBytes := (in +& out) * stride.U
          payloadContext := io.payload.map(_.context).getOrElse(0.U); phase := validate
        }
      }
      is(validate) {
        val s = draw.scratch
        val (invalid, bounds) =
          VertexShaderDescriptor.errors(draw, p, config, prefixEnd, imageCapture.map(_.io.invalid).getOrElse(false.B))
        val invalidTextures =
          capturedTextures.map(stage => !SixStageTextureStageResources.legal(stage)).getOrElse(false.B)
        when(invalid || invalidTextures) {
          fail(VertexInputStatus.invalidDescriptor.U, s.base); phase := drain
        }.elsewhen(bounds) {
          fail(VertexInputStatus.bounds.U, s.base); phase := drain
        }.otherwise { inputOffered := true.B; phase := collect }
      }
      is(collect) {
        when(
          count === capacity.U || (inputDone && count =/= 0.U) || (input.io.out.valid && input.io.out.bits.restart && count =/= 0.U)
        ) {
          prepareBatch()
        }.elsewhen(input.io.out.valid && input.io.out.bits.restart) {
          recordMetadata(
            Cat(inputIdentity.baseInstance, inputIdentity.instanceId, inputIdentity.vertexId, inputIdentity.ordinal)
          )
          record.restart := true.B; input.io.out.ready := true.B; outputValid := true.B; phase := emitRestart
        }.elsewhen(input.io.out.valid && draw.reuseOutputs && reuseChecked && reuseHit) {
          when(count =/= 0.U) { prepareBatch() }
            .otherwise {
              recordMetadata(
                Cat(inputIdentity.baseInstance, inputIdentity.instanceId, inputIdentity.vertexId, inputIdentity.ordinal)
              )
              record.position := reuseValue.position; record.varyings := reuseValue.varyings
              record.pointSize := reuseValue.pointSize; record.pointSizeWritten := reuseValue.pointSizeWritten
              input.io.out.ready := true.B; outputValid := true.B; reuseChecked := false.B; phase := emitCached
            }
        }.elsewhen(input.io.out.valid && draw.reuseOutputs && !reuseChecked) {
          phase := reuseRequest
        }.elsewhen(input.io.out.valid) {
          when(!leaseActive) {
            if (payload.nonEmpty) { allocationOffered := true.B; phase := allocate }
            else { leaseActive := true.B; resident := false.B; field := 0.U; phase := writeInput }
          }.otherwise { field := 0.U; phase := writeInput }
        }.elsewhen(inputDone && !reuseBusy) { phase := finish }
      }
      is(reuseRequest) { reuse.foreach(c => when(c.io.lookup.fire) { phase := reuseReply }) }
      is(reuseReply) {
        reuse.foreach(c =>
          when(c.io.result.fire) {
            reuseChecked := true.B; reuseHit := c.io.result.bits.hit; reuseValue := c.io.result.bits.outputs;
            phase := collect
          }
        )
      }
      is(emitCached) { when(io.out.fire) { phase := collect } }
      is(allocate) { when(allocationPrepared) { field := 0.U; phase := writeInput } }
      is(writeInput) {
        when(inputCoalescer.io.store.fire) {
          when(field === inputWords - 1.U) { phase := commitInput }.otherwise { field := field + 1.U }
        }
      }
      is(startInputFlush) { when(inputCoalescer.io.flush.fire) { inputFlushDone := false.B; phase := waitInput } }
      is(waitInput) {
        when(inputCoalescer.io.out.fire) {
          val w = inputCoalescer.io.out.bits; issue(w.address, true, w.data, w.mask)
        }
        when((inputFlushDone || inputCoalescer.io.done) && memoryDrained) { bufferedInputs := 0.U; phase := collect }
      }
      is(commitInput) {
        assert(input.io.out.valid && !input.io.out.bits.restart)
        assert(inputIdentity.identity.asUInt === draw.input.identity.asUInt)
        metadata.io.writeEnable := true.B; input.io.out.ready := true.B; count := count + 1.U; reuseChecked := false.B
        bufferedInputs := bufferedInputs + 1.U; phase := Mux(bufferedInputs === 15.U, startInputFlush, collect)
      }
      is(clearOutput) { issue(clearLine, true, 0.U, clearMask); phase := waitClear }
      is(waitClear) {
        when(stageResponse.fire) {
          when(clearLine === clearLast) { phase := invalidate }.otherwise {
            clearLine := clearNextSum.io.sum(31, 0); phase := clearOutput
          }
        }
      }
      is(invalidate) { kernelDone := false.B; invalidateOffered := true.B; phase := waitLaunch }
      is(waitLaunch) { when(!invalidateOffered && !invalidatePending) { launchOffered := true.B; phase := waitKernel } }
      is(waitKernel) { when(kernelDone) { chunk := 0.U; slice := 0.U; phase := cacheSlice } }
      is(cacheSlice) {
        when(!requested) { nextSlice() }.otherwise {
          firstShift := cacheAddress(5, 0) << 3; secondBytes := chunkBytes - firstBytes; secondLine := cacheLine + 64.U
          issue(cacheLine, false, 0.U, mask(cacheAddress(5, 0), firstBytes)); phase := waitCacheFirst
        }
      }
      is(waitCacheFirst) {
        when(stageResponse.fire) {
          val data = stageResponse.bits.readData >> firstShift
          when(secondBytes =/= 0.U) { firstPart := data; phase := cacheSecond }
            .otherwise { cache.io.writeEnable := true.B; cache.io.writeData := data; nextSlice() }
        }
      }
      is(cacheSecond) { issue(secondLine, false, 0.U, mask(0.U, secondBytes)); phase := waitCacheSecond }
      is(waitCacheSecond) {
        when(stageResponse.fire) {
          cache.io.writeEnable := true.B;
          cache.io.writeData := firstPart | (stageResponse.bits.readData << (512.U - firstShift)); nextSlice()
        }
      }
      is(metaRead) { phase := metaReply }
      is(metaReply) { recordMetadata(metadata.io.readData); slice := 0.U; phase := gather }
      is(gather) {
        when(!requested) {
          when(slice === outputWords - 1.U) { outputValid := reuseUpdateReady; phase := emitVertex }.otherwise {
            slice := slice + 1.U
          }
        }.otherwise { phase := gatherReply }
      }
      is(gatherReply) {
        val word = (cache.io.readData >> (emitIndex.pad(4)(3, 0) << 5))(31, 0)
        when(slice < 4.U) { record.position(slice(1, 0)) := word }
        for (v <- 0 until p.varyings; c <- 0 until 4) when(v.U < draw.varyingSlots && slice === (4 + 4 * v + c).U) {
          record.varyings(v)(c) := word
        }
        when(draw.version === 2.U && slice === pointSizeSlice) { record.pointSize := word }
        when(slice === outputWords - 1.U) { outputValid := reuseUpdateReady; phase := emitVertex }.otherwise {
          slice := slice + 1.U; phase := gather
        }
      }
      is(emitVertex) {
        when(!outputValid && reuseUpdateReady) { outputValid := true.B }
        when(io.out.fire) {
          when(emitIndex === count - 1.U) { phase := release }
            .elsewhen(emitIndex === chunk + chunkCount - 1.U) {
              chunk := chunk + chunkCount; slice := 0.U; phase := cacheSlice
            }
            .otherwise { emitIndex := emitIndex + 1.U; phase := metaRead }
        }
      }
      is(emitRestart) { when(io.out.fire) { phase := collect } }
      is(release) {
        if (payload.nonEmpty) { finishOffered := true.B; phase := waitRelease }
        else { leaseActive := false.B; count := 0.U; phase := Mux(stop, drain, collect) }
      }
      is(waitRelease) {
        transport.foreach { t =>
          when(t.io.done.fire) {
            leaseActive := false.B; allocationStarted := false.B; allocationPrepared := false.B;
            finishStarted := false.B; resident := false.B; count := 0.U
            phase := Mux(stop, drain, collect)
          }
        }
      }
      is(drain) {
        when(memoryDrained && controlsDrained && !outputValid) { phase := Mux(leaseActive, release, finish) }
      }
      is(finish) {
        result.identity := draw.input.identity;
        result.status := Mux(externalCancel && status === 0.U, VertexInputStatus.cancelled.U, status)
        result.faultAddress := faultAddress; result.input := inputResult; result.vertices := vertices;
        result.restarts := restarts
        result.batches := batches; result.localBatches := localBatches; result.spilledBatches := spilledBatches
        result.stagingWriteBytes := writeBytes; result.stagingReadBytes := readBytes; result.maxLocalX := maxLocalX;
        phase := complete
      }
      is(complete) { when(io.completion.fire) { phase := idle } }
    }
  }
  when(active && stop && phase =/= drain && phase =/= release && phase =/= waitRelease && phase =/= finish) {
    phase := drain
  }
  when(active && allocationFault) { fail(VertexInputStatus.bounds.U, draw.scratch.base) }
  when(active && releaseFault) { fail(VertexInputStatus.memoryFault.U, draw.scratch.base) }
  when(active && shaderFault) {
    fail(VertexShaderStatus.shaderFault.U, Mux(shader.io.trap.valid, shader.io.trap.bits.tval, draw.shaderPc))
  }
  when(active && textureFault) { fail(VertexInputStatus.memoryFault.U, texture.io.faultAddress) }
  when(active && coordinateFault) { fail(VertexInputStatus.memoryFault.U, draw.sampler.base) }
  when(active && dataFault) { fail(VertexInputStatus.memoryFault.U, memRequest.address) }
  when(active && inputFault) { fail(input.io.completion.bits.status, input.io.completion.bits.faultAddress) }
  when(active && externalCancel && status === 0.U) { status := VertexInputStatus.cancelled.U; faultAddress := 0.U }
}
