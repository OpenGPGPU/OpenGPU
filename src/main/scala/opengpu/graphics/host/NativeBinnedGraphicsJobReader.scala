package opengpu.graphics

import chisel3._
import chisel3.util._
import opengpu.config.{CachePolicy, GpuConfig}
import opengpu.core.memory.{ComputeMemoryRequest, ComputeMemoryResponse}

class NativeBinnedGraphicsCompletion(commandIdWidth: Int, p: VertexShaderStageConfig) extends Bundle {
  val commandId = UInt(commandIdWidth.W); val identity = new GraphicsWorkIdentity; val status = UInt(3.W)

  /** 0 cancellation/success,1 encoding/bounds,2 descriptor memory,3 child. */
  val faultStage = UInt(2.W); val faultAddress = UInt(32.W); val faultDraw = UInt(32.W)
  val descriptorReadBytes = UInt(64.W); val drawReadBytes = UInt(64.W)
  val issuedDraws = UInt(32.W); val completedDraws = UInt(32.W)
  val frame = new TypedVertexBinImageCompletion(p)
}

/** Four-tag GPU-memory GNJ1/GNF1/GND1 snapshot reader for the combined frame owner. Records and all descriptor replies
  * remain owned until drain. Offered begin/draw/end controls survive cancellation, then the child is cancelled.
  * Writable virtual bin/fragment/vertex staging cannot alias descriptor storage. GNC2 additionally separates image
  * allocations from writable bin/scratch roles and prevents image writes to descriptor/state storage. These are VA
  * checks; translated physical aliases still require allocation/lifetime provenance. The opt-in GND2 reader preflights
  * every GNG/GFS before begin. Its geometry sideband is part of the held draw tuple: a consumer must route it through
  * GS execution, never through the ordinary assembly/clip path. No product constructor enables this option before that
  * execution route is qualified.
  */
class NativeBinnedGraphicsJobReader(
    config: GpuConfig = GpuConfig(),
    commandIdWidth: Int = 8,
    p: VertexShaderStageConfig = VertexShaderStageConfig(),
    engines: Int = 2,
    virtualImageViews: Boolean = false,
    allowWideTileCount: Boolean = false,
    preflightDescriptors: Boolean = false,
    f: FragmentShaderConfig = FragmentShaderConfig(),
    g: GraphicsConfig = GraphicsConfig(),
    nativeAdvanced: Boolean = false,
    imageAvailable: Boolean = false,
    nativeGeometry: Boolean = false,
    nativeLayered: Boolean = false,
    preserveChildFaultAfterCancel: Boolean = false,
    sampleShading: Boolean = false,
    fragmentInterpolationAvailable: Boolean = false,
    rasterSampleMask: Boolean = false,
    fragmentPixelMask: Boolean = false,
    rasterCenterCoverage: Boolean = false,
    orderedDither: Boolean = false,
    fragmentBuffersAvailable: Boolean = false
) extends Module {
  def this(
      config: GpuConfig,
      commandIdWidth: Int,
      p: VertexShaderStageConfig,
      engines: Int,
      virtualImageViews: Boolean,
      allowWideTileCount: Boolean,
      preflightDescriptors: Boolean,
      f: FragmentShaderConfig,
      g: GraphicsConfig,
      nativeAdvanced: Boolean,
      imageAvailable: Boolean,
      nativeGeometry: Boolean,
      nativeLayered: Boolean,
      preserveChildFaultAfterCancel: Boolean,
      sampleShading: Boolean,
      fragmentInterpolationAvailable: Boolean,
      rasterSampleMask: Boolean,
      fragmentPixelMask: Boolean,
      rasterCenterCoverage: Boolean,
      orderedDither: Boolean
  ) = this(
    config,
    commandIdWidth,
    p,
    engines,
    virtualImageViews,
    allowWideTileCount,
    preflightDescriptors,
    f,
    g,
    nativeAdvanced,
    imageAvailable,
    nativeGeometry,
    nativeLayered,
    preserveChildFaultAfterCancel,
    sampleShading,
    fragmentInterpolationAvailable,
    rasterSampleMask,
    fragmentPixelMask,
    rasterCenterCoverage,
    orderedDither,
    false
  )

  require(config.xLen == 32 && commandIdWidth > 0 && commandIdWidth <= 12 && engines >= 1 && engines <= 4)
  require(
    !nativeLayered || (nativeGeometry && virtualImageViews && allowWideTileCount),
    "GNJ2/GNF3 require the geometry, translated-allocation and full-grid route"
  )
  require(
    !preserveChildFaultAfterCancel || nativeLayered,
    "late owned-child fault priority belongs to an explicit layered source route"
  )
  require(!fragmentBuffersAvailable || imageAvailable, "fragment buffers require the native resource reader")
  private val preflight = preflightDescriptors || nativeAdvanced || nativeGeometry || fragmentBuffersAvailable
  val memoryTransactions = if (preflight) 8 else 4
  import NativeBinnedGraphicsLayout._
  import NativeTypedGraphicsLayout.{check, receive, adapt}
  val io = IO(new Bundle {
    val submit = Flipped(Decoupled(new TileJobDescriptorRequest(commandIdWidth)))
    val begin = Decoupled(new TypedVertexBinImageDescriptor); val draw = Decoupled(new VertexBinDraw(p));
    val end = Decoupled(Bool())
    val geometry = if (nativeGeometry) Some(Output(Valid(new NativeGeometryProgram))) else None
    val layeredBegin = if (nativeLayered) Some(Output(new LayeredWindowPrimitiveBinImageDescriptor)) else None
    val linearMask = if (nativeLayered) Some(Output(UInt((4 * p.varyings).W))) else None
    val completionView = if (nativeLayered) Some(Output(new NativeLayeredCompletionView)) else None
    val completionViewValid = if (nativeLayered) Some(Output(Bool())) else None
    val drawCompletion = Flipped(Decoupled(new VertexBinDrawCompletion))
    val passCompletion = Flipped(Decoupled(new TypedVertexBinImageCompletion(p)))
    val memoryRequest = Decoupled(new ComputeMemoryRequest(config, 64, memoryTransactions))
    val memoryResponse = Flipped(Decoupled(new ComputeMemoryResponse(64, memoryTransactions)))
    val cancel = Input(Bool()); val cancelCore = Output(Bool()); val busy = Output(Bool())
    val completion = Decoupled(new NativeBinnedGraphicsCompletion(commandIdWidth, p))
  })
  private object Phase extends ChiselEnum {
    val idle, fetchJob, decodeJob, fetchPass, decodePass, offerBegin, fetchDraw, decodeDraw, offerDraw, waitDraw,
        offerEnd, waitPass, drain, finish, done = Value
  }
  private val phase = RegInit(Phase.idle); private val binding = Reg(new TileJobDescriptorRequest(commandIdWidth))
  private val jobRecord: NativeBinnedGraphicsJobRecord =
    if (nativeLayered) Reg(new NativeLayeredGraphicsJobRecord) else Reg(new NativeBinnedGraphicsJobRecord)
  private val frameRecord: NativeBinnedGraphicsFrameRecord =
    if (nativeLayered) Reg(new NativeLayeredGraphicsFrameRecord) else Reg(new NativeBinnedGraphicsFrameRecord)
  private val drawRecord: NativeBinnedGraphicsDrawRecord =
    if (nativeGeometry) Reg(new NativeGeometryDrawRecord) else Reg(new NativeBinnedGraphicsDrawRecord)
  private val geometryDraw = if (nativeGeometry) Some(RegInit(false.B)) else None
  private val geometryProgram = if (nativeGeometry) Some(Reg(new NativeGeometryProgram)) else None
  private val isGeometry = geometryDraw.getOrElse(false.B)
  private val geometryOffered = RegInit(false.B); private val geometryPending = RegInit(false.B)
  private val geometryBusy = WireDefault(false.B);
  private val fragmentSlots = if (nativeGeometry) Some(Reg(UInt(5.W))) else None
  private val scanning = RegInit(false.B)
  private val stateOffered = RegInit(false.B); private val statePending = RegInit(false.B)
  private val stateBusy = WireDefault(false.B)
  private val descriptorRequest = Wire(Decoupled(new ComputeMemoryRequest(config, 64, 4)))
  private val descriptorResponse = Wire(Flipped(Decoupled(new ComputeMemoryResponse(64, 4))))
  private val job = jobRecord.job; private val pass = frameRecord.frame; private val draw = drawRecord.draw
  private val result = Reg(new NativeBinnedGraphicsCompletion(commandIdWidth, p))
  private val image = Reg(new TypedVertexBinImageCompletion(p)); private val status = RegInit(0.U(3.W))
  private val faultStage = RegInit(0.U(2.W)); private val faultAddress = RegInit(0.U(32.W));
  private val faultDraw = RegInit(0.U(32.W))
  private val index = RegInit(0.U(32.W)); private val issuedDraws = RegInit(0.U(32.W));
  private val completedDraws = RegInit(0.U(32.W))
  private val arrayEnd = Reg(UInt(33.W))
  private def vertexScratchEnd: UInt = {
    val v = draw.vertex.geometry.vertex
    val stride = (config.lanes * config.warps * 4).U
    v.scratch.base.pad(48) + (7.U +& (v.attributeSlots << 2) +& (v.varyingSlots << 2) +& Mux(
      v.version === 2.U,
      1.U,
      0.U
    )) * stride
  }
  private def writablePassSpans: Seq[(UInt, UInt)] = {
    val bins = pass.bins
    Seq(
      (bins.producer.arena.base, bins.producer.arena.limit),
      (bins.bins.pool.base, bins.bins.pool.limit),
      (bins.bins.directoryBase, bins.bins.directoryLimit)
    ) ++
      pass.scratch.take(engines).map(s => (s.base, s.limit))
  }
  private def aliasesDescriptors(base: UInt, end: UInt): Bool =
    base < end && ((base < binding.base +& jobBytes.U && end > binding.base) ||
      (base < job.frameBase +& frameBytes.U && end > job.frameBase) ||
      (job.drawCount =/= 0.U && base < arrayEnd && end > job.drawBase))
  private def overlap(a: UInt, b: UInt, c: UInt, d: UInt): Bool = a < b && c < d && a < d && c < b
  private def aliasesCompletion(base: UInt, end: UInt): Bool = if (nativeLayered) {
    val v = jobRecord.asInstanceOf[NativeLayeredGraphicsJobRecord].completion
    overlap(base, end, v.base, v.base.pad(33) + NativeLayeredGraphicsLayout.completionBytes.U)
  } else false.B
  private def imageRoles: Seq[(Bool, UInt, UInt, Bool)] = {
    val d = pass.image; val enabled = TypedTileImageRules.enabled(d.pixels);
    val loads = TypedTileImageRules.loads(d.pixels)
    d.views.zipWithIndex.map { case (v, i) =>
      (enabled(i) && (v.store || loads(i) === AttachmentLoadOp.load.U), v.allocationBase, v.allocationLimit, v.store)
    } ++
      d.resolves.zipWithIndex.map { case (r, i) =>
        (r.enable && enabled(i), r.destination.allocationBase, r.destination.allocationLimit, true.B)
      }
  }
  private def aliasesImages(base: UInt, end: UInt): Bool =
    imageRoles.map { case (active, a, b, _) => active && overlap(base, end, a, b) }.reduce(_ || _)
  private val descriptorBytes = RegInit(0.U(64.W)); private val drawBytesRead = RegInit(0.U(64.W))
  private val beginOffered = RegInit(false.B); private val drawOffered = RegInit(false.B);
  private val endOffered = RegInit(false.B)
  private val begun = RegInit(false.B); private val drawPending = RegInit(false.B);
  private val passDone = RegInit(false.B); private val endAccepted = RegInit(false.B)
  private val fetchBase = Reg(UInt(32.W)); private val lineCount = Reg(UInt(6.W));
  private val issued = RegInit(0.U(6.W))
  private val offered = RegInit(false.B); private val request = Reg(new ComputeMemoryRequest(config, 64, 4))
  private val requestDraw = Reg(Bool())
  private val live = RegInit(VecInit(Seq.fill(4)(false.B))); private val lineForTag = Reg(Vec(4, UInt(6.W)))
  private val active = phase =/= Phase.idle && phase =/= Phase.done
  private val childFault = (io.drawCompletion.valid && io.drawCompletion.bits.status =/= 0.U) ||
    (io.passCompletion.valid && io.passCompletion.bits.status =/= 0.U)
  private val stop = status =/= 0.U || io.cancel || childFault
  private val fetching = phase === Phase.fetchJob || phase === Phase.fetchPass || phase === Phase.fetchDraw
  private val drained = !offered && !live.asUInt.orR
  private val allDrained =
    drained && !stateOffered && !statePending && !stateBusy && !geometryOffered && !geometryPending && !geometryBusy
  private val passFinished = passDone || io.passCompletion.fire
  private def fail(code: UInt, stage: UInt, address: UInt = 0.U): Unit = when(status === 0.U && !io.cancel) {
    status := code; faultStage := stage; faultAddress := address; faultDraw := index
  }
  private def childFail(code: UInt, address: UInt): Unit = {
    if (preserveChildFaultAfterCancel) {
      // Called only after the original child identity/ordinal checks. An
      // accepted child store may return its actual fault after draw abort;
      // preserve that cause in the coarse result as well as the full frame.
      when((status === 0.U || status === 4.U) && code =/= 0.U && code =/= 4.U) {
        status := code; faultStage := 3.U; faultAddress := address; faultDraw := index
      }.otherwise { fail(code, 3.U, address) }
    } else { fail(code, 3.U, address) }
  }
  private def fetch(next: Phase.Type, base: UInt, lines: Int): Unit = {
    assert(drained, "native descriptor fetch must not reuse live line tags")
    fetchBase := base; lineCount := lines.U; issued := 0.U; phase := next
  }
  private def clearDraw(): Unit = {
    drawRecord := 0.U.asTypeOf(drawRecord); geometryDraw.foreach(_ := false.B)
    geometryProgram.foreach(p => p := 0.U.asTypeOf(p))
  }
  private def drawValidated(): Unit = {
    when(!scanning) { drawOffered := true.B; phase := Phase.offerDraw }
      .elsewhen(index +& 1.U === job.drawCount) {
        scanning := false.B; index := 0.U; beginOffered := true.B; phase := Phase.offerBegin
      }
      .otherwise {
        index := index + 1.U; clearDraw()
        fetch(
          Phase.fetchDraw,
          (job.drawBase + (index +& 1.U) * job.drawStride)(31, 0),
          NativeBinnedGraphicsLayout.drawBytes / 64
        )
      }
  }
  private def nextDraw(): Unit = {
    clearDraw();
    fetch(Phase.fetchDraw, (job.drawBase + index * job.drawStride)(31, 0), NativeBinnedGraphicsLayout.drawBytes / 64)
  }
  io.submit.ready := phase === Phase.idle && !io.cancel; io.busy := phase =/= Phase.idle
  io.begin.valid := beginOffered; io.begin.bits := pass
  io.draw.valid := drawOffered; NativeTypedGraphicsLayout.adapt(draw, io.draw.bits)
  io.geometry.foreach { o => o.valid := io.draw.valid && isGeometry; o.bits := geometryProgram.get }
  io.linearMask.foreach(_ := drawRecord.linearMask(4 * p.varyings - 1, 0))
  if (nativeLayered) {
    val d = io.layeredBegin.get; val r = frameRecord.asInstanceOf[NativeLayeredGraphicsFrameRecord]
    d.version := 1.U; d.bins := pass.bins; d.image.version := r.layered.version; d.image.layers := r.layered.layers
    d.image.image := pass.image; d.image.sourcePitch := r.layered.sourcePitch;
    d.image.resolvePitch := r.layered.resolvePitch
    d.states := pass.states; d.scratchStride := pass.scratchStride; d.scratch := pass.scratch
    io.completionView.get := jobRecord.asInstanceOf[NativeLayeredGraphicsJobRecord].completion
    // No completion-store permission is published until every draw/GNG/GFS
    // preflight and frame/output alias check has passed and the pass binds.
    io.completionViewValid.get := begun
  }
  io.end.valid := endOffered; io.end.bits := true.B
  io.cancelCore := begun && !passDone && stop && !beginOffered && !drawOffered && !endOffered
  io.drawCompletion.ready := begun && !passDone
  io.passCompletion.ready := begun && !passDone
  io.completion.valid := phase === Phase.done; io.completion.bits := result
  when(active && io.cancel && status === 0.U) {
    status := 4.U; faultStage := 0.U; faultAddress := 0.U; faultDraw := index
  }

  when(io.begin.fire) { beginOffered := false.B; begun := true.B }
  when(io.draw.fire) { drawOffered := false.B; drawPending := true.B; issuedDraws := issuedDraws + 1.U }
  when(io.end.fire) { endOffered := false.B; endAccepted := true.B }
  when(io.drawCompletion.fire) {
    assert(drawPending, "native job received an unowned draw completion")
    drawPending := false.B; completedDraws := completedDraws + 1.U
    val r = io.drawCompletion.bits
    when(r.identity.asUInt =/= job.identity.asUInt || r.ordinal =/= index) { fail(7.U, 3.U) }
      .elsewhen(r.status =/= 0.U) { childFail(r.status, r.source.source.source.source.faultAddress) }
  }
  when(io.passCompletion.fire) {
    image := io.passCompletion.bits; passDone := true.B; drawOffered := false.B; endOffered := false.B
    when(
      io.passCompletion.bits.identity.asUInt =/= job.identity.asUInt ||
        (io.passCompletion.bits.status === 0.U && (!(endAccepted || io.end.fire) || completedDraws =/= job.drawCount))
    ) { fail(7.U, 3.U) }
      .elsewhen(io.passCompletion.bits.status =/= 0.U) {
        childFail(
          io.passCompletion.bits.status,
          Mux(
            io.passCompletion.bits.source.sourceFaultValid,
            io.passCompletion.bits.source.sourceFault.source.source.source.faultAddress,
            0.U
          )
        )
      }
  }

  descriptorRequest.valid := offered; descriptorRequest.bits := request
  private val responseTag = descriptorResponse.bits.transactionId
  private val responseOwned = live(responseTag) || (descriptorRequest.fire && request.transactionId === responseTag)
  descriptorResponse.ready := responseOwned
  when(descriptorResponse.valid) { assert(responseOwned, "native job received an unowned descriptor reply") }
  when(fetching && !stop && !offered && issued < lineCount && !live.asUInt.andR) {
    val tag = PriorityEncoder(~live.asUInt)
    request := 0.U.asTypeOf(request); request.address := fetchBase + (issued << 6); request.sizeLog2 := 6.U
    request.cachePolicy := CachePolicy.uncached; request.transactionId := tag
    requestDraw := phase === Phase.fetchDraw
    lineForTag(tag) := issued; issued := issued + 1.U; offered := true.B
  }
  when(descriptorRequest.fire) {
    offered := false.B; live(request.transactionId) := true.B
    when(requestDraw) { drawBytesRead := drawBytesRead + 64.U }.otherwise { descriptorBytes := descriptorBytes + 64.U }
  }
  private val replyLine = lineForTag(responseTag)
  private val writeReply = descriptorResponse.fire && !descriptorResponse.bits.fault && !stop
  private val jobFieldsMapped =
    if (nativeLayered) NativeLayeredGraphicsLayout.jobFields(jobRecord.asInstanceOf[NativeLayeredGraphicsJobRecord])
    else jobFields(jobRecord)
  private val passFieldsMapped =
    if (nativeLayered)
      NativeLayeredGraphicsLayout.frameFields(frameRecord.asInstanceOf[NativeLayeredGraphicsFrameRecord])
    else frameFields(frameRecord)
  private val drawFieldsMapped =
    if (nativeGeometry) NativeGeometryDrawLayout.fields(drawRecord.asInstanceOf[NativeGeometryDrawRecord])
    else drawFields(drawRecord)
  check(jobRecord, jobFieldsMapped, jobWords); check(frameRecord, passFieldsMapped, frameWords);
  check(drawRecord, drawFieldsMapped, drawWords)
  private val badJob = receive(
    jobFieldsMapped,
    jobWords,
    if (nativeLayered) NativeLayeredGraphicsLayout.jobMagic else jobMagic,
    replyLine,
    descriptorResponse.bits.readData,
    writeReply && phase === Phase.fetchJob,
    recordVersion = if (nativeLayered) NativeLayeredGraphicsLayout.jobVersion else 1
  )
  private val badPass = receive(
    passFieldsMapped,
    frameWords,
    if (nativeLayered) NativeLayeredGraphicsLayout.frameMagic else frameMagic,
    replyLine,
    descriptorResponse.bits.readData,
    writeReply && phase === Phase.fetchPass,
    recordVersion = if (nativeLayered) NativeLayeredGraphicsLayout.frameVersion else 1
  )
  private val badDraw = receive(
    drawFieldsMapped,
    drawWords,
    drawMagic,
    replyLine,
    descriptorResponse.bits.readData,
    writeReply && phase === Phase.fetchDraw,
    alternateRecord =
      if (nativeGeometry) Some((NativeGeometryDrawLayout.magic, NativeGeometryDrawLayout.version)) else None
  )
  if (nativeGeometry) {
    when(writeReply && phase === Phase.fetchDraw && replyLine === 0.U) {
      geometryDraw.get := descriptorResponse.bits.readData(31, 0) === NativeGeometryDrawLayout.magic.U
    }
  }
  when(descriptorResponse.fire) {
    live(responseTag) := false.B
    when(descriptorResponse.bits.fault) { fail(3.U, 2.U, fetchBase + (replyLine << 6)) }
      .elsewhen(!stop && Mux(phase === Phase.fetchJob, badJob, Mux(phase === Phase.fetchPass, badPass, badDraw))) {
        fail(1.U, 1.U, fetchBase + (replyLine << 6))
      }
  }
  // Separate ownership for GFS reads. Four spare descriptor IDs are used;
  // renderer IDs remain at 16+. Every offered lookup and read survives cancel.
  if (preflight) {
    val lookup = Wire(Decoupled(new TypedFragmentStateLookup))
    val result = Wire(Decoupled(new TypedFragmentStateResult(f)))
    val (stateRequest, stateResponse, active) = if (fragmentBuffersAvailable) {
      val reader = Module(
        new TypedFragmentImageStateReader(
          config,
          f,
          g,
          nativeAdvanced,
          geometryInput = nativeGeometry,
          sampleShading = sampleShading,
          primitiveIdInput = fragmentPixelMask,
          fragmentInterpolationAvailable = fragmentInterpolationAvailable,
          rasterSampleMask = rasterSampleMask,
          rasterCenterCoverage = rasterCenterCoverage,
          orderedDither = orderedDither,
          fragmentBuffersAvailable = true
        )
      )
      reader.io.in.valid := lookup.valid; reader.io.in.bits.state := lookup.bits
      lookup.ready := reader.io.in.ready
      reader.io.invalidate := io.submit.fire; reader.io.cancel := stop && !stateOffered
      result.valid := reader.io.out.valid; reader.io.out.ready := result.ready
      val publication = reader.io.out.bits
      val tasks = publication.fragmentBuffers.get
      val root = publication.state.image
      // No output, bin or command interval may overlap a GIR2 root or its
      // immutable tables. Allocation provenance still belongs to the publisher.
      def unsafe(base: UInt, limit: UInt): Bool =
        aliasesDescriptors(base, limit) || aliasesCompletion(base, limit) ||
          overlap(base, limit, draw.vertex.geometry.vertex.scratch.base, vertexScratchEnd) ||
          writablePassSpans.map { case (a, b) => overlap(base, limit, a, b) }.reduce(_ || _) ||
          (if (virtualImageViews) aliasesImages(base, limit) else false.B)
      val aliases = root.version === 2.U && (unsafe(root.address, root.address +& 64.U) ||
        (publication.image.enabled && unsafe(publication.image.table.base, publication.image.table.limit)) ||
        (tasks.storage.enabled && unsafe(tasks.storage.table.base, tasks.storage.table.limit)) ||
        (tasks.counter.enabled && unsafe(tasks.counter.table.base, tasks.counter.table.limit)))
      result.bits.identity := pass.states.identity; result.bits.handle := draw.state
      result.bits.status := Mux(publication.status === 0.U && aliases, 2.U, publication.status)
      result.bits.stateValid := publication.stateValid && !aliases
      result.bits.state := publication.state
      result.bits.hit := publication.stateHit; result.bits.readLines := publication.stateReadLines
      (reader.io.memoryRequest, reader.io.memoryResponse, reader.io.busy)
    } else {
      val reader = Module(
        new TypedFragmentStateReader(
          config,
          f,
          g,
          imageAvailable,
          nativeAdvanced,
          geometryInput = nativeGeometry,
          sampleShading = sampleShading,
          primitiveIdInput = fragmentPixelMask,
          fragmentInterpolationAvailable = fragmentInterpolationAvailable,
          rasterSampleMask = rasterSampleMask,
          rasterCenterCoverage = rasterCenterCoverage,
          orderedDither = orderedDither
        )
      )
      reader.io.lookup <> lookup; result <> reader.io.result
      reader.io.invalidate := io.submit.fire; reader.io.cancel := stop && !stateOffered
      (reader.io.memoryRequest, reader.io.memoryResponse, reader.io.busy)
    }
    lookup.valid := stateOffered; lookup.bits.arena := pass.states
    lookup.bits.handle := draw.state
    result.ready := statePending
    stateBusy := active
    when(lookup.fire) { stateOffered := false.B; statePending := true.B }
    when(result.fire) {
      statePending := false.B
      val r = result.bits
      val scratchSafe = (0 until 4)
        .map { e =>
          val view = TypedFragmentStateLayout.scratch(r.state, e)
          e.U >= r.state.engineCount || (!aliasesDescriptors(view.base, view.limit) &&
            (if (virtualImageViews) !aliasesImages(view.base, view.limit) else true.B))
        }
        .reduce(_ && _)
      val fs = r.state.fragment
      val outputSafe = !aliasesCompletion(fs.shaderPc, fs.shaderPc.pad(33) + 4.U) &&
        !(fs.uniforms.version =/= 0.U && aliasesCompletion(fs.uniforms.address, fs.uniforms.address.pad(33) + 64.U)) &&
        !(fs.resources.version =/= 0.U && aliasesCompletion(fs.resources.address, fs.resources.address.pad(33) + 64.U))
      val compatible = NativeBinnedDescriptorPreflight.fragment(
        r.state,
        draw,
        pass,
        engines,
        nativeAdvanced,
        if (nativeGeometry) Some(isGeometry) else None
      ) && scratchSafe && outputSafe
      when(stop) { phase := Phase.drain }
        .elsewhen(r.status =/= 0.U || !r.stateValid || !compatible) {
          fail(
            Mux(r.status =/= 0.U, r.status, 1.U),
            Mux(r.status === 3.U, 2.U, 1.U),
            (pass.states.base + draw.state.pad(64) * TypedFragmentStateLayout.bytes.U)(31, 0)
          )
          phase := Phase.drain
        }
        .otherwise {
          if (nativeGeometry) {
            when(isGeometry) { fragmentSlots.get := r.state.fragment.varyingSlots; geometryOffered := true.B }
              .otherwise { drawValidated() }
          } else { drawValidated() }
        }
    }
    val childRequest = Wire(Decoupled(new ComputeMemoryRequest(config, 64, 4)))
    val childResponse = Wire(Flipped(Decoupled(new ComputeMemoryResponse(64, 4))))
    if (nativeGeometry) {
      val geometry = Module(new NativeGeometryProgramReader(config, p, geometryAvailable = true))
      geometry.io.in.valid := geometryOffered
      geometry.io.in.bits.resources := drawRecord.asInstanceOf[NativeGeometryDrawRecord].geometry
      geometry.io.in.bits.identity := job.identity; geometry.io.in.bits.tag := index
      geometry.io.in.bits.topology := draw.vertex.geometry.topology
      geometry.io.in.bits.vertexVaryingSlots := draw.vertex.geometry.vertex.varyingSlots
      geometry.io.in.bits.fragmentVaryingSlots := fragmentSlots.get
      geometry.io.cancel := stop && !geometryOffered; geometry.io.out.ready := geometryPending
      geometryBusy := geometry.io.busy
      when(geometry.io.in.fire) { geometryOffered := false.B; geometryPending := true.B }
      when(geometry.io.out.fire) {
        geometryPending := false.B; val r = geometry.io.out.bits
        when(stop) { phase := Phase.drain }
          .elsewhen(
            r.status =/= 0.U || r.tag =/= index || r.identity.asUInt =/= job.identity.asUInt ||
              !ScreenLinearInterpolation
                .legal(drawRecord.linearMask, r.program.fragmentVaryingSlots, r.program.flatMask) ||
              aliasesCompletion(r.program.code.base, r.program.code.limit) ||
              (r.program.uniforms.version =/= 0.U && aliasesCompletion(
                r.program.uniforms.address,
                r.program.uniforms.address.pad(33) + 64.U
              ))
          ) {
            val ownerMismatch = r.tag =/= index || r.identity.asUInt =/= job.identity.asUInt
            fail(
              Mux(r.status =/= 0.U, r.status, Mux(ownerMismatch, 7.U, 1.U)),
              Mux(r.status === 3.U, 2.U, 1.U),
              Mux(r.faultAddressValid, r.faultAddress, drawRecord.asInstanceOf[NativeGeometryDrawRecord].geometry.base)
            )
            phase := Phase.drain
          }
          .otherwise { geometryProgram.get := r.program; drawValidated() }
      }
      // No ID reuse until the previous child has drained its held result.
      // GFS and GNG share the existing four spare tags; no capacity is removed.
      val selectGeometry = geometryOffered || geometryPending || geometry.io.busy
      assert(
        !(selectGeometry && (stateOffered || statePending || active)),
        "native GFS/GNG memory ownership overlapped"
      )
      childRequest.valid := Mux(selectGeometry, geometry.io.memoryRequest.valid, stateRequest.valid)
      childRequest.bits := Mux(selectGeometry, geometry.io.memoryRequest.bits, stateRequest.bits)
      geometry.io.memoryRequest.ready := childRequest.ready && selectGeometry
      stateRequest.ready := childRequest.ready && !selectGeometry
      geometry.io.memoryResponse.valid := childResponse.valid && selectGeometry;
      geometry.io.memoryResponse.bits := childResponse.bits
      stateResponse.valid := childResponse.valid && !selectGeometry;
      stateResponse.bits := childResponse.bits
      childResponse.ready := Mux(selectGeometry, geometry.io.memoryResponse.ready, stateResponse.ready)
    } else {
      childRequest <> stateRequest; stateResponse <> childResponse
    }
    val arbiter = Module(new RRArbiter(new ComputeMemoryRequest(config, 64, 8), 2))
    val queue = Module(new Queue(new ComputeMemoryRequest(config, 64, 8), 2, pipe = true))
    val requests = Seq(descriptorRequest, childRequest)
    val responses = Seq(descriptorResponse, childResponse)
    val id = io.memoryResponse.bits.transactionId
    for (i <- 0 until 2) {
      arbiter.io.in(i).valid := requests(i).valid; arbiter.io.in(i).bits := requests(i).bits
      arbiter.io.in(i).bits.transactionId := Cat(i.U(1.W), requests(i).bits.transactionId)
      requests(i).ready := arbiter.io.in(i).ready
      responses(i).valid := io.memoryResponse.valid && id(2) === i.U
      responses(i).bits := io.memoryResponse.bits; responses(i).bits.transactionId := id(1, 0)
    }
    queue.io.enq <> arbiter.io.out; io.memoryRequest <> queue.io.deq
    io.memoryResponse.ready := Mux(id(2), childResponse.ready, descriptorResponse.ready)
    when(childRequest.fire) { descriptorBytes := descriptorBytes + 64.U }
  } else {
    io.memoryRequest <> descriptorRequest; descriptorResponse <> io.memoryResponse
  }
  switch(phase) {
    is(Phase.idle) {
      when(io.submit.fire) {
        binding := io.submit.bits; jobRecord := 0.U.asTypeOf(jobRecord); frameRecord := 0.U.asTypeOf(frameRecord);
        clearDraw()
        image := 0.U.asTypeOf(image); status := 0.U; faultStage := 0.U; faultAddress := 0.U; faultDraw := 0.U;
        index := 0.U
        issuedDraws := 0.U; completedDraws := 0.U; descriptorBytes := 0.U; drawBytesRead := 0.U
        scanning := false.B; stateOffered := false.B; statePending := false.B; geometryOffered := false.B;
        geometryPending := false.B
        begun := false.B; passDone := false.B; drawPending := false.B; endAccepted := false.B; beginOffered := false.B;
        drawOffered := false.B; endOffered := false.B
        val end = io.submit.bits.base +& NativeBinnedGraphicsLayout.jobBytes.U
        when(
          !io.submit.bits.envelopeValid || io.submit.bits.base(5, 0) =/= 0.U || io.submit.bits.limit > (BigInt(
            1
          ) << 32).U || end > io.submit.bits.limit
        ) {
          status := 1.U; faultStage := 1.U; faultAddress := io.submit.bits.base; phase := Phase.finish
        }.otherwise { fetch(Phase.fetchJob, io.submit.bits.base, NativeBinnedGraphicsLayout.jobBytes / 64) }
      }
    }
    is(Phase.fetchJob) {
      when(stop) { phase := Phase.drain }.elsewhen(issued === lineCount && drained) { phase := Phase.decodeJob }
    }
    is(Phase.decodeJob) {
      val passEnd = job.frameBase +& NativeBinnedGraphicsLayout.frameBytes.U
      val drawEnd =
        job.drawBase.pad(96) + (job.drawCount - 1.U) * job.drawStride + NativeBinnedGraphicsLayout.drawBytes.U
      val badPassBounds =
        job.frameBase(5, 0) =/= 0.U || job.frameLimit > (BigInt(1) << 32).U || passEnd > job.frameLimit
      val badCompletion =
        if (nativeLayered)
          !NativeLayeredGraphicsLayout.completionLegal(
            jobRecord.asInstanceOf[NativeLayeredGraphicsJobRecord].completion
          )
        else false.B
      val badDrawBounds = job.drawCount =/= 0.U && (job.drawBase(5, 0) =/= 0.U || job.drawStride(5, 0) =/= 0.U ||
        job.drawStride < NativeBinnedGraphicsLayout.drawBytes.U || job.drawLimit > (BigInt(
          1
        ) << 32).U || drawEnd > job.drawLimit)
      when(stop) { phase := Phase.drain }
        .elsewhen(!headerLegal(jobRecord.header) || badPassBounds || badDrawBounds || badCompletion) {
          fail(
            1.U,
            1.U,
            Mux(!headerLegal(jobRecord.header), binding.base, Mux(badPassBounds, job.frameBase, job.drawBase))
          );
          phase := Phase.drain
        }
        .otherwise {
          arrayEnd := Mux(job.drawCount === 0.U, job.drawBase.pad(33), drawEnd(32, 0))
          frameRecord := 0.U.asTypeOf(frameRecord);
          fetch(Phase.fetchPass, job.frameBase, NativeBinnedGraphicsLayout.frameBytes / 64)
        }
    }
    is(Phase.fetchPass) {
      when(stop) { phase := Phase.drain }.elsewhen(issued === lineCount && drained) { phase := Phase.decodePass }
    }
    is(Phase.decodePass) {
      val bins = pass.bins
      val writable = writablePassSpans
      val immutable = !writable
        .map { case (base, end) =>
          aliasesDescriptors(base, end) || aliasesCompletion(base, end) ||
          (if (preflight) overlap(base, end, pass.states.base, pass.states.limit) else false.B)
        }
        .reduce(_ || _)
      val imageAliases =
        if (virtualImageViews)
          imageRoles
            .map { case (active, base, end, write) =>
              active && (writable.map { case (a, b) => overlap(base, end, a, b) }.reduce(_ || _) ||
                aliasesCompletion(base, end) || (write && (aliasesDescriptors(base, end) || overlap(
                  base,
                  end,
                  pass.states.base,
                  pass.states.limit
                ))))
            }
            .reduce(_ || _)
        else false.B
      // GNJ1/GNF1 retain their record sizes and offsets. Frame payload v2
      // widens only the existing tile-count word; v1 keeps canonical zero
      // high bits and is accepted by every previous runtime profile.
      val frameVersion = if (nativeLayered) {
        val ext = frameRecord.asInstanceOf[NativeLayeredGraphicsFrameRecord].layered
        pass.version === 3.U && ext.version === 1.U && ext.layers >= 1.U && ext.layers <= 256.U &&
        bins.bins.tileCount > 0.U && bins.bins.tileCount <= 65536.U &&
        !aliasesCompletion(binding.base, binding.base.pad(33) + jobBytes.U) &&
        !aliasesCompletion(job.frameBase, job.frameBase.pad(33) + frameBytes.U) &&
        !aliasesCompletion(job.drawBase, arrayEnd) && !aliasesCompletion(pass.states.base, pass.states.limit)
      } else
        (pass.version === 1.U && !bins.bins.tileCount(31, 16).orR) ||
        (allowWideTileCount.B && pass.version === 2.U && bins.bins.tileCount > 0.U && bins.bins.tileCount <= 65536.U)
      val compatible = headerLegal(frameRecord.header) && frameVersion &&
        pass.image.pixels.colors.identity.asUInt === job.identity.asUInt && pass.states.identity.asUInt === job.identity.asUInt &&
        bins.producer.arena.identity.asUInt === job.identity.asUInt && bins.bins.pool.identity.asUInt === job.identity.asUInt && immutable && !imageAliases
      when(stop) { phase := Phase.drain }
        .elsewhen(!compatible) {
          val countWord = passFieldsMapped.find(_.name == "frame.bins.bins.tileCount").get.word
          val legacyCountPadding = pass.version === 1.U && bins.bins.tileCount(31, 16).orR
          fail(1.U, 1.U, Mux(legacyCountPadding, job.frameBase + ((countWord / 16) * 64).U, job.frameBase));
          phase := Phase.drain
        }
        .otherwise {
          if (preflight) {
            when(job.drawCount =/= 0.U) { scanning := true.B; nextDraw() }
              .otherwise { beginOffered := true.B; phase := Phase.offerBegin }
          } else { beginOffered := true.B; phase := Phase.offerBegin }
        }
    }
    is(Phase.offerBegin) {
      when(io.begin.fire) {
        when(stop) { phase := Phase.drain }
          .elsewhen(job.drawCount === 0.U) { endOffered := true.B; phase := Phase.offerEnd }
          .otherwise { nextDraw() }
      }
    }
    is(Phase.fetchDraw) {
      when(stop || passFinished) { phase := Phase.drain }.elsewhen(issued === lineCount && drained) {
        phase := Phase.decodeDraw
      }
    }
    is(Phase.decodeDraw) {
      val v = draw.vertex.geometry.vertex
      val vertexEnd = vertexScratchEnd
      val staticAdmission =
        if (preflight)
          NativeBinnedDescriptorPreflight.vertex(
            draw,
            p,
            config,
            pass,
            g,
            if (nativeGeometry) Some(isGeometry) else None
          ) &&
          !overlap(v.scratch.base, vertexEnd, pass.states.base, pass.states.limit)
        else true.B
      val geometryAdmission = if (nativeGeometry) {
        val resources = drawRecord.asInstanceOf[NativeGeometryDrawRecord].geometry
        val end = resources.base +& NativeGeometryProgramLayout.bytes.U
        val writable = Seq(
          (pass.bins.producer.arena.base, pass.bins.producer.arena.limit),
          (pass.bins.bins.pool.base, pass.bins.bins.pool.limit),
          (pass.bins.bins.directoryBase, pass.bins.bins.directoryLimit),
          (v.scratch.base, vertexEnd)
        ) ++ pass.scratch.take(engines).map(v => (v.base, v.limit))
        val aliases = aliasesCompletion(resources.base, end) || writable
          .map { case (a, b) => overlap(resources.base, end, a, b) }
          .reduce(_ || _) ||
          (if (virtualImageViews)
             imageRoles
               .map { case (active, a, b, write) => active && write && overlap(resources.base, end, a, b) }
               .reduce(_ || _)
           else false.B)
        Mux(
          isGeometry,
          NativeGeometryResources.enabled(resources) && !aliases,
          NativeGeometryResources.disabled(resources)
        )
      } else true.B
      val inputSafe = !v.input.bindings.zipWithIndex
        .map { case (binding, i) =>
          v.input.attributes.map(a => a.enabled && a.bindingIndex === i.U).reduce(_ || _) && aliasesCompletion(
            binding.base,
            binding.limit
          )
        }
        .reduce(_ || _) &&
        !(v.input.indexFormat =/= 0.U && aliasesCompletion(v.input.indices.base, v.input.indices.limit)) &&
        !(draw.vertex.geometry.indirect.mode =/= 0.U && aliasesCompletion(
          draw.vertex.geometry.indirect.view.base,
          draw.vertex.geometry.indirect.view.limit
        ))
      val outputSafe = inputSafe && !aliasesCompletion(v.scratch.base, vertexEnd) &&
        !aliasesCompletion(v.shaderPc, v.shaderPc.pad(33) + 4.U) &&
        !(v.uniforms.version =/= 0.U && aliasesCompletion(v.uniforms.address, v.uniforms.address.pad(33) + 64.U)) &&
        !(v.resources.version =/= 0.U && aliasesCompletion(v.resources.address, v.resources.address.pad(33) + 64.U))
      val linearLegal = if (nativeLayered && fragmentInterpolationAvailable) {
        isGeometry || ScreenLinearInterpolation.legal(
          drawRecord.linearMask,
          v.varyingSlots,
          draw.vertex.geometry.flatMask
        )
      } else !drawRecord.linearMask.orR
      val compatible = headerLegal(drawRecord.header) && fit(
        draw,
        p
      ) && staticAdmission && geometryAdmission && linearLegal && outputSafe && !aliasesDescriptors(
        v.scratch.base,
        vertexEnd
      ) &&
        (if (virtualImageViews) !aliasesImages(v.scratch.base, vertexEnd) else true.B) &&
        v.input.identity.asUInt === job.identity.asUInt
      when(stop || passFinished) { phase := Phase.drain }
        .elsewhen(!compatible) { fail(1.U, 1.U, fetchBase); phase := Phase.drain }
        .otherwise {
          when(scanning || isGeometry) { stateOffered := true.B; phase := Phase.waitDraw }
            .otherwise { drawOffered := true.B; phase := Phase.offerDraw }
        }
    }
    is(Phase.offerDraw) {
      when(passFinished) { phase := Phase.drain }.elsewhen(io.draw.fire) {
        phase := Mux(stop, Phase.drain, Phase.waitDraw)
      }
    }
    is(Phase.waitDraw) {
      when(
        !scanning && !stateOffered && !statePending && !stateBusy && !geometryOffered && !geometryPending && !geometryBusy
      ) {
        when(stop || passFinished) { phase := Phase.drain }
          .elsewhen(io.drawCompletion.fire) {
            when(
              io.drawCompletion.bits.status =/= 0.U || io.drawCompletion.bits.ordinal =/= index || io.drawCompletion.bits.identity.asUInt =/= job.identity.asUInt
            ) { phase := Phase.drain }
              .elsewhen(index +& 1.U === job.drawCount) { endOffered := true.B; phase := Phase.offerEnd }
              .otherwise {
                index := index + 1.U; clearDraw()
                fetch(
                  Phase.fetchDraw,
                  (job.drawBase + (index +& 1.U) * job.drawStride)(31, 0),
                  NativeBinnedGraphicsLayout.drawBytes / 64
                )
              }
          }
      }
    }
    is(Phase.offerEnd) { when(passFinished) { phase := Phase.drain }.elsewhen(io.end.fire) { phase := Phase.waitPass } }
    is(Phase.waitPass) { when(stop || passFinished) { phase := Phase.drain } }
    is(Phase.drain) {
      when(allDrained && !beginOffered && !drawOffered && !endOffered && (!begun || passDone) && !drawPending) {
        phase := Phase.finish
      }
    }
    is(Phase.finish) {
      assert(
        allDrained && (!begun || passDone) && !drawPending,
        "native completion must retain all descriptor and image ownership"
      )
      result.commandId := binding.commandId; result.identity := job.identity; result.status := status;
      result.faultStage := faultStage
      result.faultAddress := faultAddress; result.faultDraw := faultDraw; result.descriptorReadBytes := descriptorBytes;
      result.drawReadBytes := drawBytesRead
      result.issuedDraws := issuedDraws; result.completedDraws := completedDraws; result.frame := image
      when(status === 0.U) { assert(begun && passDone && completedDraws === job.drawCount) }
      phase := Phase.done
    }
    is(Phase.done) { when(io.completion.fire) { phase := Phase.idle } }
  }
}
