package opengpu.graphics

import chisel3._
import chisel3.experimental.hierarchy.Instantiate
import chisel3.util._
import chisel3.reflect.DataMirror
import opengpu.config.GpuConfig
import opengpu.core.memory.{ComputeMemoryRequest, ComputeMemoryResponse, ShaderPayloadBinding}
import opengpu.system.{SharedCuGraphicsPort, SharedCuShaderConfig}

class VertexFragmentDraw(p: VertexShaderStageConfig, f: FragmentShaderConfig) extends Bundle {
  val version = UInt(8.W); val vertex = new VertexRasterDraw(p); val fragment = new FragmentShaderDraw(f)
}
class VertexFragmentCompletion extends Bundle {
  val identity = new GraphicsWorkIdentity; val status = UInt(3.W)

  /** True when vertex/clip/viewport data came from an immutable bin record. */
  val preparedGeometry = Bool()

  /** 0 success/cancellation,1 preflight,2 geometry/raster,3 fragment. */
  val faultStage = UInt(2.W); val faultAddress = UInt(32.W)
  val vertex = new VertexRasterCompletion; val fragment = new FragmentShaderCompletion; val outputQuads = UInt(99.W)
}

/** One draw owns GPU input through ordered raw typed fragment exports. Two clients share the enclosing physical CU pool
  * and payload service. Explicit source EOF, prospective/queued payload pins and accepted traffic survive
  * cancellation/fault drain; completion retains VM ownership until consumed. Native bin/host admission and typed
  * attachment consumption remain external.
  */
class VertexFragmentPipeline(
    config: GpuConfig = GpuConfig(),
    p: VertexShaderStageConfig = VertexShaderStageConfig(),
    f: FragmentShaderConfig = FragmentShaderConfig(),
    shared: SharedCuShaderConfig = SharedCuShaderConfig(4),
    g: GraphicsConfig = GraphicsConfig(),
    viewport: Fp32ViewportConfig = Fp32ViewportConfig(),
    useSramBlackBoxes: Boolean = false,
    payload: Option[ShaderPayloadConfig] = None,
    payloadOwner: Int = 0,
    preparedGeometry: Boolean = false,
    depthFormatInput: Boolean = false,
    groupedTexture: Boolean = false,
    transformFeedback: Boolean = false,
    earlyDepthInput: Boolean = false,
    geometryInput: Boolean = false,
    fragmentImageAvailable: Boolean = false,
    sampleShading: Boolean = false,
    primitiveIdInput: Boolean = false,
    geometryMaskControl: Boolean = false,
    checkedFragmentTextures: Boolean = false,
    retainFragmentInterpolation: Boolean = false,
    rasterSampleMask: Boolean = false,
    fragmentBuffersAvailable: Boolean = false
) extends Module {
  // Keep the preceding JVM constructor for callers without fragment buffers.
  def this(
      config: GpuConfig,
      p: VertexShaderStageConfig,
      f: FragmentShaderConfig,
      shared: SharedCuShaderConfig,
      g: GraphicsConfig,
      viewport: Fp32ViewportConfig,
      useSramBlackBoxes: Boolean,
      payload: Option[ShaderPayloadConfig],
      payloadOwner: Int,
      preparedGeometry: Boolean,
      depthFormatInput: Boolean,
      groupedTexture: Boolean,
      transformFeedback: Boolean,
      earlyDepthInput: Boolean,
      geometryInput: Boolean,
      fragmentImageAvailable: Boolean,
      sampleShading: Boolean,
      primitiveIdInput: Boolean,
      geometryMaskControl: Boolean,
      checkedFragmentTextures: Boolean,
      retainFragmentInterpolation: Boolean,
      rasterSampleMask: Boolean
  ) = this(
      config,
      p,
      f,
      shared,
      g,
      viewport,
      useSramBlackBoxes,
      payload,
      payloadOwner,
      preparedGeometry,
      depthFormatInput,
      groupedTexture,
      transformFeedback,
      earlyDepthInput,
      geometryInput,
      fragmentImageAvailable,
      sampleShading,
      primitiveIdInput,
      geometryMaskControl,
      checkedFragmentTextures,
      retainFragmentInterpolation,
      rasterSampleMask,
      false
    )

  def this(
      config: GpuConfig,
      p: VertexShaderStageConfig,
      f: FragmentShaderConfig,
      shared: SharedCuShaderConfig,
      g: GraphicsConfig,
      viewport: Fp32ViewportConfig,
      useSramBlackBoxes: Boolean,
      payload: Option[ShaderPayloadConfig],
      payloadOwner: Int,
      preparedGeometry: Boolean,
      depthFormatInput: Boolean,
      groupedTexture: Boolean,
      transformFeedback: Boolean,
      earlyDepthInput: Boolean,
      geometryInput: Boolean,
      fragmentImageAvailable: Boolean,
      sampleShading: Boolean,
      primitiveIdInput: Boolean,
      geometryMaskControl: Boolean,
      checkedFragmentTextures: Boolean
  ) =
    this(
      config,
      p,
      f,
      shared,
      g,
      viewport,
      useSramBlackBoxes,
      payload,
      payloadOwner,
      preparedGeometry,
      depthFormatInput,
      groupedTexture,
      transformFeedback,
      earlyDepthInput,
      geometryInput,
      fragmentImageAvailable,
      sampleShading,
      primitiveIdInput,
      geometryMaskControl,
      checkedFragmentTextures,
      false
    )

  def this(
      config: GpuConfig,
      p: VertexShaderStageConfig,
      f: FragmentShaderConfig,
      shared: SharedCuShaderConfig,
      g: GraphicsConfig,
      viewport: Fp32ViewportConfig,
      useSramBlackBoxes: Boolean,
      payload: Option[ShaderPayloadConfig],
      payloadOwner: Int,
      preparedGeometry: Boolean,
      depthFormatInput: Boolean,
      groupedTexture: Boolean,
      transformFeedback: Boolean,
      earlyDepthInput: Boolean,
      geometryInput: Boolean,
      fragmentImageAvailable: Boolean,
      sampleShading: Boolean,
      primitiveIdInput: Boolean
  ) =
    this(
      config,
      p,
      f,
      shared,
      g,
      viewport,
      useSramBlackBoxes,
      payload,
      payloadOwner,
      preparedGeometry,
      depthFormatInput,
      groupedTexture,
      transformFeedback,
      earlyDepthInput,
      geometryInput,
      fragmentImageAvailable,
      sampleShading,
      primitiveIdInput,
      false
    )

  require(!geometryMaskControl || geometryInput, "GS pixel-mask transport requires geometry provenance")

  // Preserve the previous full JVM constructor; it never enables ABI8/9.
  def this(
      config: GpuConfig,
      p: VertexShaderStageConfig,
      f: FragmentShaderConfig,
      shared: SharedCuShaderConfig,
      g: GraphicsConfig,
      viewport: Fp32ViewportConfig,
      useSramBlackBoxes: Boolean,
      payload: Option[ShaderPayloadConfig],
      payloadOwner: Int,
      preparedGeometry: Boolean,
      depthFormatInput: Boolean,
      groupedTexture: Boolean,
      transformFeedback: Boolean,
      earlyDepthInput: Boolean,
      geometryInput: Boolean,
      fragmentImageAvailable: Boolean,
      sampleShading: Boolean
  ) =
    this(
      config,
      p,
      f,
      shared,
      g,
      viewport,
      useSramBlackBoxes,
      payload,
      payloadOwner,
      preparedGeometry,
      depthFormatInput,
      groupedTexture,
      transformFeedback,
      earlyDepthInput,
      geometryInput,
      fragmentImageAvailable,
      sampleShading,
      false
    )

  require(!transformFeedback || !preparedGeometry, "feedback belongs to original vertex work,not prepared replay")
  require(!sampleShading || preparedGeometry, "sample planes require retained original prepared geometry")
  require(!rasterSampleMask || sampleShading)
  require(!retainFragmentInterpolation || preparedGeometry, "interpolation queries require original prepared geometry")
  require(!geometryInput || preparedGeometry, "geometry builtins require a retained prepared primitive")
  require(p.varyings == f.varyings, "vertex and fragment interface capacities must match")
  payload.foreach(q => require(payloadOwner >= 0 && payloadOwner + 1 < q.owners))
  private val shaderConfig = shared.copy(shaderPayload = None); private val payloadConfig = payload
  val io = IO(new Bundle {
    val feedback = if (transformFeedback) Some(new TransformFeedbackPipelineIO(config)) else None
    val grouped =
      if (groupedTexture)
        Some(new NativeRgba8TextureRendererPorts(shaderConfig.numComputeUnits, if (preparedGeometry) 1 else 2))
      else None
    val draw = Flipped(Decoupled(new VertexFragmentDraw(p, f))); val out = Decoupled(new FragmentShaderQuad(f, g))
    val primitive = if (preparedGeometry) Some(Input(new WindowPrimitive(p))) else None
    val geometry = if (geometryInput) Some(Input(Valid(UInt(32.W)))) else None
    val depthFormat = if (depthFormatInput) Some(Input(UInt(3.W))) else None
    val earlyDepth = if (earlyDepthInput) Some(Input(new FragmentEarlyDepthState)) else None
    val completion = Decoupled(new VertexFragmentCompletion)
    val shared = Flipped(
      new SharedCuGraphicsPort(
        config,
        shaderConfig.taskIdWidth,
        shaderConfig.numComputeUnits,
        imageAvailable = fragmentImageAvailable,
        fragmentInterpolationAvailable = retainFragmentInterpolation,
        fragmentBuffersAvailable = fragmentBuffersAvailable
      )
    )
    val fragmentImageTask = if (fragmentImageAvailable) Some(Input(new ShaderImageTask)) else None
    val fragmentBuffers = Option.when(fragmentBuffersAvailable)(Input(new opengpu.system.FragmentBufferTasks))
    val fragmentTextures = Option.when(checkedFragmentTextures)(Input(new SixStageTextureStageResources))
    val fragmentInterpolationVersion = Option.when(retainFragmentInterpolation)(Input(UInt(8.W)))
    val rasterMask = Option.when(rasterSampleMask)(Input(UInt(5.W)))
    val payload = payloadConfig.map(q => Vec(2, new FragmentPayloadPort(config, q)))
    val poolPayload = payloadConfig.map(q => Output(Valid(new ShaderPayloadBinding(config, q))))
    val payloadPins = payloadConfig.map(q => Output(Vec(4, Valid(new ShaderPayloadPin(q)))))
    val memoryRequest = Decoupled(new ComputeMemoryRequest(config, 64, 8))
    val memoryResponse = Flipped(Decoupled(new ComputeMemoryResponse(64, 8)))
    val fragmentEvents = Output(new FragmentPerformanceEvents)
    val cancel = Input(Bool()); val busy = Output(Bool())
  })
  private val vertex =
    if (!preparedGeometry)
      Some(
        Module(
          new VertexRasterPipeline(
            config,
            p,
            shaderConfig,
            g,
            viewport,
            useSramBlackBoxes,
            payload,
            payloadOwner,
            centroidInput = true,
            depthFormatInput = true,
            groupedTexture = groupedTexture,
            transformFeedback = transformFeedback
          )
        )
      )
    else None
  private val fragment = Module(
    new FragmentShaderStage(
      config,
      f,
      shaderConfig,
      g,
      useSramBlackBoxes,
      payload,
      payloadOwner + 1,
      groupedTexture = groupedTexture,
      earlyDepthInput = earlyDepthInput,
      geometryInput = geometryInput,
      imageAvailable = fragmentImageAvailable,
      sampleShading = sampleShading,
      primitiveIdInput = primitiveIdInput,
      geometryMaskControl = geometryMaskControl,
      checkedTextures = checkedFragmentTextures,
      retainInterpolation = retainFragmentInterpolation,
      fragmentBuffersAvailable = fragmentBuffersAvailable
    )
  )
  io.fragmentInterpolationVersion.foreach { version =>
    fragment.io.fragmentInterpolationVersion.get := RegEnable(version, io.draw.fire)
  }
  fragment.io.earlyDepth.foreach(_ := io.earlyDepth.get)
  io.fragmentTextures.foreach(stage => fragment.io.stageTextures.get := RegEnable(stage, io.draw.fire))
  private val fragmentImage =
    if (fragmentImageAvailable) Some(Module(new GraphicsImageDrawCapture(fragmentBuffersAvailable))) else None
  fragmentImage.foreach { c =>
    c.io.capture := io.draw.fire; c.io.task := io.fragmentImageTask.get
    c.io.identity := io.draw.bits.fragment.identity; c.io.sideEffectFree := io.draw.bits.fragment.earlyDepthSafe
    fragment.io.imageTask.get := c.io.captured
    io.fragmentBuffers.foreach { buffers =>
      c.io.fragmentBuffers.get := buffers
      fragment.io.fragmentBuffers.get := c.io.capturedBuffers.get
    }
  }
  private val router = Module(
    new SharedShaderTaskRouter(
      config,
      shared.numComputeUnits,
      2,
      shared.taskIdWidth,
      shaderPayload = payload,
      imageAvailable = fragmentImageAvailable,
      fragmentInterpolationAvailable = retainFragmentInterpolation,
      fragmentBuffersAvailable = fragmentBuffersAvailable
    )
  )
  router.io.clients(1) <> fragment.io.shared; io.shared <> router.io.pool
  io.fragmentEvents := fragment.io.performance
  if (groupedTexture) {
    val ports = io.grouped.get
    vertex.foreach { v => ports.client(0) <> v.io.grouped.get; ports.cuMask(0) := v.io.shared.owned }
    val fragmentIndex = if (preparedGeometry) 0 else 1
    ports.client(fragmentIndex) <> fragment.io.grouped.get
    ports.cuMask(fragmentIndex) := fragment.io.shared.owned
  }
  private val vertexDraw = Wire(Decoupled(new VertexRasterDraw(p)))
  private val vertexOut = Wire(Decoupled(new Fp32RasterizedQuad(p, g, retainFragmentInterpolation)))
  private val vertexCompletion = Wire(Decoupled(new VertexRasterCompletion))
  private val vertexCancel = Wire(Bool()); private val vertexBusy = Wire(Bool())
  private val vertexRequest = Wire(Decoupled(new ComputeMemoryRequest(config, 64, 4)))
  private val vertexResponse = Wire(Decoupled(new ComputeMemoryResponse(64, 4)))
  private val primitive = if (preparedGeometry) Some(Reg(new WindowPrimitive(p))) else None
  private val geometry = if (geometryInput) Some(Reg(Valid(UInt(32.W)))) else None
  geometry.foreach(v => fragment.io.geometry.get := v)
  private val depthFormat = Reg(UInt(3.W))
  when(io.draw.fire) { depthFormat := io.depthFormat.getOrElse(TypedDepthFormat.d24.U) }
  private val centroidMask = Wire(UInt((p.varyings * 4).W))
  private val samplePlane = Wire(Bool())
  private def tie(d: Data, direction: ActualDirection): Unit = d match {
    case r: Record                                         => r.elements.values.foreach(tie(_, direction))
    case v: Vec[_]                                         => v.foreach(tie(_, direction))
    case b: Bool if DataMirror.directionOf(b) == direction => b := false.B
    case s: SInt if DataMirror.directionOf(s) == direction => s := 0.S
    case u: UInt if DataMirror.directionOf(u) == direction => u := 0.U
    case _                                                 => ()
  }
  if (preparedGeometry) {
    val raster = Instantiate(
      new Fp32PrimitiveRasterEngine(p, g, false, 8, sampleShading, retainFragmentInterpolation, rasterSampleMask)
    )
    raster.io.in.valid := vertexDraw.valid; raster.io.in.bits.primitive := primitive.get;
    raster.io.in.bits.state := vertexDraw.bits.raster
    raster.io.in.bits.centroidMask := centroidMask
    raster.io.in.bits.linearMask := primitive.get.clipped.linearMask
    raster.io.perSample.foreach(_ := samplePlane)
    raster.io.rasterMask.foreach(_ := RegEnable(io.rasterMask.get, io.draw.fire))
    val resolution = PolygonDepthResolution.evaluate(depthFormat, primitive.get.vertices.map(_.windowDepth))
    raster.io.in.bits.depthRoundTowardZero := TypedDepthFormat.floating(depthFormat)
    raster.io.in.bits.depthOffset.enabled := vertexDraw.bits.raster.polygonOffsetEnable && resolution.available
    raster.io.in.bits.depthOffset.factor := vertexDraw.bits.raster.polygonOffsetFactor
    raster.io.in.bits.depthOffset.units := vertexDraw.bits.raster.polygonOffsetUnits
    raster.io.in.bits.depthOffset.resolution := resolution.value
    vertexDraw.ready := raster.io.in.ready; vertexOut <> raster.io.out; vertexBusy := raster.io.busy;
    raster.io.cancel := vertexCancel
    vertexCompletion.valid := raster.io.completion.valid; raster.io.completion.ready := vertexCompletion.ready
    val r = raster.io.completion.bits; val c = vertexCompletion.bits
    c := 0.U.asTypeOf(c); c.identity := r.identity; c.status := r.status; c.inputParts := 1.U; c.rasterParts := 1.U;
    c.culledParts := r.culled.asUInt
    c.outputQuads := r.outputQuads; c.coveredLanes := r.coveredLanes; c.helperLanes := r.helperLanes;
    c.coveredSamples := r.coveredSamples
    c.rasterQuads := r.rasterQuads; c.discardedQuads := r.discardedQuads;
    c.interpolationOperations := r.arithmeticOperations
    c.arithmeticStatus := r.arithmeticStatus; c.packingStatus := r.packingStatus; c.rasterFaultValid := r.status =/= 0.U
    c.interpolationFault := r.interpolationFault; c.faultSequence := r.sequence; c.faultPrimitiveId := r.primitiveId;
    c.faultInstanceId := r.instanceId
    c.faultPartIndex := r.partIndex; c.faultX := r.faultX; c.faultY := r.faultY; c.faultLane := r.faultLane
    tie(router.io.clients(0), ActualDirection.Input)
    vertexRequest.valid := false.B; vertexRequest.bits := 0.U.asTypeOf(vertexRequest.bits);
    vertexResponse.ready := false.B
    payload.foreach { _ =>
      tie(io.payload.get(0), ActualDirection.Output);
      router.io.clientPayload.get(0) := 0.U.asTypeOf(router.io.clientPayload.get(0))
    }
  } else {
    val v = vertex.get
    if (transformFeedback) {
      val scope = Reg(new TransformFeedbackScope)
      when(io.draw.fire) { scope := io.feedback.get.scope }
      TransformFeedbackPipelineIO.forward(
        io.feedback.get,
        v.io.feedback.get,
        Mux(io.draw.fire, io.feedback.get.scope, scope),
        !io.busy
      )
    }
    v.io.draw <> vertexDraw; vertexOut <> v.io.out; vertexCompletion <> v.io.completion
    v.io.centroidMask.get := centroidMask
    v.io.depthFormat.get := depthFormat
    v.io.cancel := vertexCancel; vertexBusy := v.io.busy; vertexRequest <> v.io.memoryRequest;
    v.io.memoryResponse <> vertexResponse
    if (fragmentImageAvailable) {
      val client = router.io.clients(0); val upstream = v.io.shared
      client.nativeResources := upstream.nativeResources; client.uniformResources := upstream.uniformResources
      client.imageTask.get := 0.U.asTypeOf(new ShaderImageTask)
      client.fragmentBuffers.foreach(b => b := 0.U.asTypeOf(b))
      client.launch <> upstream.launch; client.completion <> upstream.completion; client.trap <> upstream.trap
      client.texture <> upstream.texture; upstream.owned := client.owned; upstream.taskIds := client.taskIds
      client.invalidate <> upstream.invalidate; client.invalidateDone <> upstream.invalidateDone
    } else { router.io.clients(0) <> v.io.shared }
  }
  private object State extends ChiselEnum { val idle, validate, run, finish, complete = Value }
  private val phase = RegInit(State.idle); private val descriptor = Reg(new VertexFragmentDraw(p, f));
  private val result = Reg(new VertexFragmentCompletion)
  centroidMask := descriptor.fragment.centroidMask;
  samplePlane := FragmentInputAbi.hasSample(descriptor.fragment.version)
  private val vertexOffered = RegInit(false.B); private val vertexStarted = RegInit(false.B);
  private val vertexDone = RegInit(false.B)
  private val fragmentOffered = RegInit(false.B); private val fragmentStarted = RegInit(false.B);
  private val fragmentDone = RegInit(false.B)
  private val vertexResult = Reg(new VertexRasterCompletion);
  private val fragmentResult = Reg(new FragmentShaderCompletion)
  private val preflightStatus = RegInit(0.U(3.W)); private val cancelled = RegInit(false.B);
  private val exported = RegInit(0.U(99.W))
  private val contexts = Reg(Vec(2, UInt(32.W)))
  private val externalCancel = io.cancel || io.payload.map(v => VecInit(v.map(_.cancel)).asUInt.orR).getOrElse(false.B)
  private val cancelDraw = externalCancel || cancelled
  private val active = phase =/= State.idle && phase =/= State.complete
  vertexDraw.valid := vertexOffered; vertexDraw.bits := descriptor.vertex
  fragment.io.draw.valid := fragmentOffered; fragment.io.draw.bits := descriptor.fragment
  when(vertexDraw.fire) { vertexOffered := false.B; vertexStarted := true.B }
  when(fragment.io.draw.fire) { fragmentOffered := false.B; fragmentStarted := true.B }
  vertexCancel := vertexStarted && (cancelDraw || fragment.io.cancelSource)
  fragment.io.cancel := fragmentStarted && cancelDraw
  fragment.io.in.valid := vertexOut.valid && fragmentStarted
  fragment.io.in.bits := vertexOut.bits; vertexOut.ready := fragmentStarted && fragment.io.in.ready
  fragment.io.inputEnd.valid := vertexStarted && !vertexDone && vertexCompletion.valid
  fragment.io.inputEnd.bits.identity := vertexCompletion.bits.identity
  fragment.io.inputEnd.bits.status := vertexCompletion.bits.status;
  fragment.io.inputEnd.bits.quads := vertexCompletion.bits.outputQuads
  vertexCompletion.ready := fragmentStarted && !vertexDone && fragment.io.inputEnd.ready
  when(vertexCompletion.fire) { vertexResult := vertexCompletion.bits; vertexDone := true.B }
  fragment.io.completion.ready := fragmentStarted && !fragmentDone
  when(fragment.io.completion.fire) {
    assert(vertexDone, "fragment completion escaped source EOF")
    assert(fragment.io.completion.bits.inputQuads === vertexResult.outputQuads, "fragment input stream lost a quad")
    assert(fragment.io.completion.bits.outputQuads === exported, "fragment export count disagrees with consumer")
    fragmentResult := fragment.io.completion.bits; fragmentDone := true.B
  }
  io.out <> fragment.io.out
  when(io.out.fire) { exported := exported + 1.U }
  payload.foreach { _ =>
    val clients = Seq((1, fragment.io.payload.get)) ++ vertex.toSeq.map(v => (0, v.io.payload.get))
    for ((i, client) <- clients) {
      io.payload.get(i) <> client; client.context := contexts(i)
      client.cancel := io.payload.get(i).cancel && (if (i == 0) vertexStarted else fragmentStarted)
      router.io.clientPayload.get(i) := client.task
    }
    io.poolPayload.get := router.io.poolPayload.get; io.payloadPins.get := router.io.payloadPins.get
  }

  private val memoryArbiter = Module(new RRArbiter(new ComputeMemoryRequest(config, 64, 8), 2))
  private val memoryQueue = Module(new Queue(new ComputeMemoryRequest(config, 64, 8), 1))
  private val sources = Seq(vertexRequest, fragment.io.memoryRequest)
  for ((source, i) <- sources.zipWithIndex) {
    memoryArbiter.io.in(i).valid := source.valid; memoryArbiter.io.in(i).bits := source.bits
    memoryArbiter.io.in(i).bits.transactionId := Cat(i.U(1.W), source.bits.transactionId);
    source.ready := memoryArbiter.io.in(i).ready
  }
  memoryQueue.io.enq <> memoryArbiter.io.out; io.memoryRequest <> memoryQueue.io.deq
  private val responses = Seq(vertexResponse, fragment.io.memoryResponse)
  private val responseOwner = io.memoryResponse.bits.transactionId(2)
  for ((target, i) <- responses.zipWithIndex) {
    target.valid := io.memoryResponse.valid && responseOwner === i.U; target.bits := io.memoryResponse.bits
    target.bits.transactionId := io.memoryResponse.bits.transactionId(1, 0)
  }
  io.memoryResponse.ready := Mux(responseOwner, fragment.io.memoryResponse.ready, vertexResponse.ready)
  private val inFlight = RegInit(0.U(4.W))
  inFlight := inFlight + io.memoryRequest.fire.asUInt - io.memoryResponse.fire.asUInt
  when(io.memoryResponse.fire) {
    assert(inFlight.orR || io.memoryRequest.fire, "unowned composed graphics memory reply")
  }
  private val memoryDrained = inFlight === 0.U && !memoryQueue.io.deq.valid
  io.draw.ready := phase === State.idle && !externalCancel;
  io.busy := phase =/= State.idle || io.feedback.map(_.busy).getOrElse(false.B)
  io.completion.valid := phase === State.complete; io.completion.bits := result
  when(active && externalCancel) { cancelled := true.B }
  private def overlap(a: VertexInputView, b: VertexInputView): Bool = a.base < b.limit && a.limit > b.base
  switch(phase) {
    is(State.idle) {
      when(io.draw.fire) {
        descriptor := io.draw.bits; preflightStatus := 0.U; cancelled := false.B; exported := 0.U
        primitive.foreach(_ := io.primitive.get)
        geometry.foreach(_ := io.geometry.get)
        vertexStarted := false.B; fragmentStarted := false.B; vertexDone := false.B; fragmentDone := false.B
        vertexResult := 0.U.asTypeOf(vertexResult); fragmentResult := 0.U.asTypeOf(fragmentResult)
        vertexResult.identity := (if (preparedGeometry) io.primitive.get.clipped.primitive.identity
                                  else io.draw.bits.vertex.vertex.geometry.vertex.input.identity)
        fragmentResult.identity := io.draw.bits.fragment.identity
        for (i <- 0 until 2) contexts(i) := io.payload.map(_(i).context).getOrElse(0.U)
        phase := State.validate
      }
    }
    is(State.validate) {
      val v = descriptor.vertex.vertex.geometry.vertex; val f = descriptor.fragment
      val (invalid, bounds) = FragmentShaderDescriptor.errors(
        f,
        this.f,
        g,
        config,
        geometryInput = geometryInput,
        sampleShading = sampleShading,
        primitiveIdInput = primitiveIdInput,
        geometryMaskControl = geometryMaskControl
      )
      val identity = primitive.map(_.clipped.primitive.identity).getOrElse(v.input.identity)
      val slots = primitive.map(_.clipped.primitive.varyingSlots).getOrElse(v.varyingSlots)
      val matching =
        identity.asUInt === f.identity.asUInt && slots === f.varyingSlots && descriptor.vertex.raster.sampleMode === f.sampleMode &&
          (!FragmentInputAbi.hasGeometry(f.version) || geometry.map(_.valid).getOrElse(false.B))
      val inputAlias = v.input.bindings.zipWithIndex
        .map { case (b, i) =>
          v.input.attributes.map(a => a.enabled && a.bindingIndex === i.U).reduce(_ || _) && overlap(f.scratch, b)
        }
        .reduce(_ || _) || (v.input.indexFormat =/= 0.U && overlap(f.scratch, v.input.indices))
      val aliases = if (preparedGeometry) false.B else overlap(v.scratch, f.scratch) || inputAlias
      when(externalCancel) { phase := State.finish }
        .elsewhen(
          descriptor.version =/= 1.U || invalid || fragmentImage
            .map(_.io.invalid)
            .getOrElse(false.B) || !matching || aliases ||
            !Fp32RasterState.legal(descriptor.vertex.raster, g) || !TypedDepthFormat.valid(depthFormat) ||
            (!preparedGeometry.B && contexts(0) =/= contexts(1))
        ) {
          preflightStatus := 1.U; phase := State.finish
        }
        .elsewhen(bounds) { preflightStatus := 2.U; phase := State.finish }
        .otherwise { vertexOffered := true.B; fragmentOffered := true.B; phase := State.run }
    }
    is(State.run) {
      when(vertexDone && fragmentDone && !vertexBusy && !fragment.io.busy && router.io.drained && memoryDrained) {
        phase := State.finish
      }
    }
    is(State.finish) {
      result := 0.U.asTypeOf(result);
      result.identity := Mux(
        preparedGeometry.B,
        descriptor.fragment.identity,
        descriptor.vertex.vertex.geometry.vertex.input.identity
      )
      result.preparedGeometry := preparedGeometry.B
      result.vertex := vertexResult; result.fragment := fragmentResult; result.outputQuads := exported
      val status = Mux(
        preflightStatus =/= 0.U,
        preflightStatus,
        Mux(fragmentResult.status =/= 0.U, fragmentResult.status, Mux(cancelled || externalCancel, 4.U, 0.U))
      )
      result.status := status
      result.faultStage := Mux(
        preflightStatus =/= 0.U,
        1.U,
        Mux(fragmentResult.faultSource === 7.U, 2.U, Mux(fragmentResult.faultSource =/= 0.U, 3.U, 0.U))
      )
      result.faultAddress := Mux(
        preflightStatus =/= 0.U,
        descriptor.fragment.scratch.base,
        Mux(
          fragmentResult.faultSource === 7.U,
          vertexResult.source.source.source.source.faultAddress,
          fragmentResult.faultAddress
        )
      )
      phase := State.complete
    }
    is(State.complete) { when(io.completion.fire) { phase := State.idle } }
  }
  when(io.completion.valid) {
    assert(
      !vertexBusy && !fragment.io.busy && router.io.drained && memoryDrained,
      "draw completion escaped shader/memory drain"
    )
  }
}
