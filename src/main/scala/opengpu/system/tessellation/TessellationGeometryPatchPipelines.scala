package opengpu.system

import chisel3._
import chisel3.util._
import opengpu.config.GpuConfig
import opengpu.core.memory.{CacheLineInvalidate, ComputeMemoryRequest, ComputeMemoryResponse}
import opengpu.graphics._
import opengpu.graphics.tessellation._

/** Crosslinks only: the actual SystemClient and raw GS child retain their stage-specific admission checks. Neither this
  * metadata nor constructor availability authorizes code, original GEM views or a product route.
  */
object TessellationGeometryPatchPipelineLink {
  def legal(
      taskId: UInt,
      tesOutputComponents: UInt,
      scope: TessellationUniformTaskResources,
      binding: ValidIO[TessellationInputPatchBinding],
      geometry: TessellationGeometryRawBinding
  ): Bool = {
    val hasUniforms = scope.control.resources.version =/= 0.U || scope.evaluation.resources.version =/= 0.U
    TessellationInputPatchBinding.legal(binding, taskId) &&
    geometry.expectedTesTaskId === taskId && geometry.tesLanguagePatchId === binding.bits.inputPatchPrimitiveId &&
    geometry.tesOutputComponents === tesOutputComponents &&
    (!hasUniforms || scope.identity.asUInt === geometry.identity.asUInt)
  }

  /** Visible debt of the exclusive TCS/TES logical route. Accepted translation, routing and invalidation credits remain
    * the separate external predicate. Static resource/binding/cancel bits are not transaction offers.
    */
  def offersDrained(
      shared: SharedCuGraphicsPort,
      textures: Seq[SharedCuTexturePort],
      uniformOffer: Bool,
      trapOffer: Bool,
      invalidateOffer: Bool,
      invalidateDoneOffer: Bool
  ): Bool = {
    val textureOffers = (shared.texture.toSeq ++ textures).map(t =>
      t.scalar.valid || t.vector.valid || t.scalarWriteback.valid || t.vectorWriteback.valid
    )
    val tessellationOffers = shared.tessellation.toSeq.flatMap(
      _.map(t => t.request.valid || t.result.valid || t.park.valid || t.resume.valid || t.finish.valid)
    )
    val evaluationOffers = shared.evaluationPatch.toSeq.flatMap(_.map(t => t.request.valid || t.result.valid))
    val geometryOffers = shared.geometryEvent.toSeq.flatMap(_.map(_.valid))
    val base = Seq(
      shared.launch.valid,
      shared.completion.valid,
      shared.trap.valid,
      shared.owned.orR,
      shared.invalidate.valid,
      shared.invalidateDone.valid,
      uniformOffer,
      trapOffer,
      invalidateOffer,
      invalidateDoneOffer
    )
    !(base ++ textureOffers ++ tessellationOffers ++ evaluationOffers ++ geometryOffers).reduce(_ || _)
  }
}

class TessellationSystemIsolineGeometryViewportTask(
    config: GpuConfig,
    p: VertexShaderStageConfig,
    w: Int,
    checkedTextures: Boolean = false
) extends Bundle {
  val source = new TessellationCuIsolineSystemTask(config, w, checkedTextures)
  val inputPatchBinding = Valid(new TessellationInputPatchBinding)
  val geometry = new TessellationGeometryPatchDispatchTask(p, w)
}
class TessellationSystemIsolineGeometryViewportCompletion(p: VertexShaderStageConfig, w: Int) extends Bundle {
  val patch = new TessellationGeometryPatchDispatchResult(p, w)

  /** Qualified original typed report; captured only on actual completion.fire. */
  val sourceValid = Bool(); val source = new TessellationCuIsolineCompletion
}

/** Real isoline TCS/TES -> raw word bridge -> GS -> clip/viewport. No old TES mapper, VS, extra CU or factory. The
  * caller supplies separately filtered tessellation and GS logical routes. Both transport predicates cover only their
  * respective owner's accepted and held-offer credits, never unrelated FS/VS or whole-system idle. Input patch binding
  * remains an explicit ownership identity even if the optional shader-visible language service is disabled.
  */
class TessellationSystemIsolineGeometryViewportPipeline(
    config: GpuConfig,
    p: VertexShaderStageConfig,
    w: Int,
    numComputeUnits: Int,
    viewport: Fp32ViewportConfig = Fp32ViewportConfig(),
    useSramBlackBoxes: Boolean = false,
    tessellationUniforms: Boolean = false,
    evaluationPatchAvailable: Boolean = false,
    tessellationInfoAvailable: Boolean = false,
    exclusiveGsSequence: Boolean = false,
    transformFeedback: Boolean = false,
    checkedTextures: Boolean = false,
    groupedTexture: Boolean = false
) extends Module {
  def this(
      config: GpuConfig,
      p: VertexShaderStageConfig,
      w: Int,
      numComputeUnits: Int,
      viewport: Fp32ViewportConfig,
      useSramBlackBoxes: Boolean,
      tessellationUniforms: Boolean,
      evaluationPatchAvailable: Boolean,
      tessellationInfoAvailable: Boolean
  ) =
    this(
      config,
      p,
      w,
      numComputeUnits,
      viewport,
      useSramBlackBoxes,
      tessellationUniforms,
      evaluationPatchAvailable,
      tessellationInfoAvailable,
      false
    )
  private val sourceCredits = TessellationGeometryTextureCredits.patch(tessellationUniforms, checkedTextures)
  private val geometryCredits = TessellationGeometryTextureCredits.geometry(checkedTextures)
  val io = IO(new Bundle {
    val textureGroups = Option.when(groupedTexture)(new NativeRgba8TextureRendererPorts(numComputeUnits, 3))
    val task = Flipped(Decoupled(new TessellationSystemIsolineGeometryViewportTask(config, p, w, checkedTextures)))
    val opened = Decoupled(UInt(2.W)); val load = Flipped(Decoupled(new TessellationPatchAccess))
    val seal = Flipped(Decoupled(Bool())); val inspect = Flipped(Decoupled(new TessellationPatchAccess))
    val reply = Decoupled(new TessellationContextReply)
    val out = Decoupled(new GeometryWindowPrimitive(p))
    val outProvenance = Valid(new TessellationGeometryViewportProvenance(w))
    val completion = Decoupled(new TessellationSystemIsolineGeometryViewportCompletion(p, w))
    val nextSequenceExclusive = if (exclusiveGsSequence) Some(Output(UInt(65.W))) else None
    val sourceShared = Flipped(
      new SharedCuGraphicsPort(
        config,
        w,
        numComputeUnits,
        geometryAvailable = true,
        tessellationAvailable = true,
        evaluationPatchAvailable = evaluationPatchAvailable,
        tessellationInfoAvailable = tessellationInfoAvailable
      )
    )
    val sourceTexture = Vec(numComputeUnits, new SharedCuTexturePort(config))
    val sourceUniformMemoryRequest =
      if (tessellationUniforms) Some(Decoupled(new ComputeMemoryRequest(config, 64, sourceCredits))) else None
    val sourceUniformMemoryResponse =
      if (tessellationUniforms) Some(Flipped(Decoupled(new ComputeMemoryResponse(64, sourceCredits)))) else None
    val sourceTrap = Decoupled(new TaggedGraphicsTrap(config, w, numComputeUnits))
    val sourceInvalidate = Flipped(Decoupled(new CacheLineInvalidate(config)))
    val sourceInvalidateDone = Decoupled(new CacheLineInvalidate(config))
    val geometryShared = Flipped(new SharedCuGraphicsPort(config, w, numComputeUnits, geometryAvailable = true))
    val geometryMemoryRequest = Decoupled(new ComputeMemoryRequest(config, 64, geometryCredits))
    val geometryMemoryResponse = Flipped(Decoupled(new ComputeMemoryResponse(64, geometryCredits)))
    val geometryInvalidate = Flipped(Decoupled(new CacheLineInvalidate(config)))
    val geometryInvalidateDone = Decoupled(new CacheLineInvalidate(config))
    val feedback = Option.when(transformFeedback)(new TransformFeedbackPipelineIO(config))
    val sourceTransportDrained = Input(Bool()); val geometryTransportDrained = Input(Bool())
    val cancel = Input(Bool()); val busy = Output(Bool()); val drained = Output(Bool())
  })
  private val source = Module(
    new TessellationCuIsolineSystemClient(
      config,
      w,
      numComputeUnits,
      tessellationUniforms,
      evaluationPatchAvailable,
      tessellationInfoAvailable,
      sixStageTexture = checkedTextures,
      groupedTexture = groupedTexture,
      useSramBlackBoxes = useSramBlackBoxes
    )
  )
  private val owner = Module(new TessellationGeometryPatchDispatch(p, w, 0, exclusiveGsSequence))
  private val geometry = Module(
    new TessellationGeometryViewportPipeline(
      config,
      p,
      w,
      numComputeUnits,
      0,
      viewport,
      useSramBlackBoxes,
      exclusiveGsSequence,
      transformFeedback,
      checkedTextures,
      groupedTexture
    )
  )
  private val sourceTask = Reg(new TessellationCuIsolineSystemTask(config, w, checkedTextures))
  private val inputBinding = Reg(Valid(new TessellationInputPatchBinding))
  private val sourceReport = Reg(new TessellationCuIsolineCompletion)
  private val feedbackCommand = io.feedback.map(_.command.valid).getOrElse(false.B)
  owner.io.task.valid := io.task.valid && !feedbackCommand
  owner.io.task.bits := io.task.bits.geometry
  io.task.ready := owner.io.task.ready && !feedbackCommand
  owner.io.tupleLegal := TessellationGeometryPatchPipelineLink.legal(
    io.task.bits.source.patch.control.patch.context.taskId,
    io.task.bits.source.patch.outputComponents,
    io.task.bits.source.uniforms,
    io.task.bits.inputPatchBinding,
    io.task.bits.geometry.link
  ) && (if (checkedTextures) SixStageTextureTaskBinding.legal(io.task.bits.source.textureTask.get) else true.B)
  when(io.task.fire) {
    sourceTask := io.task.bits.source; inputBinding := io.task.bits.inputPatchBinding
    sourceReport := 0.U.asTypeOf(sourceReport)
  }
  source.io.task.valid := owner.io.sourceTask.valid; source.io.task.bits := sourceTask
  owner.io.sourceTask.ready := source.io.task.ready
  if (tessellationInfoAvailable) source.io.inputPatchBinding.get := inputBinding
  source.io.cancel := owner.io.sourceCancel; owner.io.sourceBusy := source.io.busy
  private val uniformOffer = io.sourceUniformMemoryRequest.map(_.valid).getOrElse(false.B) ||
    io.sourceUniformMemoryResponse.map(_.valid).getOrElse(false.B)
  owner.io.sourceTransportDrained := io.sourceTransportDrained && TessellationGeometryPatchPipelineLink.offersDrained(
    source.io.shared,
    io.sourceTexture.toSeq,
    uniformOffer,
    io.sourceTrap.valid,
    io.sourceInvalidate.valid,
    io.sourceInvalidateDone.valid
  )
  io.opened <> source.io.opened; source.io.load <> io.load; source.io.seal <> io.seal
  source.io.inspect <> io.inspect; io.reply <> source.io.reply
  // Direct original TES words, before all mapping/flat. Only genuine domain
  // width padding is performed; the original tuple task ID is never replaced.
  owner.io.evaluated.valid := source.io.out.valid; source.io.out.ready := owner.io.evaluated.ready
  owner.io.evaluated.bits := 0.U.asTypeOf(owner.io.evaluated.bits)
  owner.io.evaluated.bits.taskId := source.io.out.bits.taskId
  owner.io.evaluated.bits.sequence := source.io.out.bits.sequence.pad(16)
  owner.io.evaluated.bits.point := source.io.out.bits.point
  for (v <- 0 until 2) owner.io.evaluated.bits.vertices(v) := source.io.out.bits.vertices(v)
  owner.io.sourceCompletion.valid := source.io.completion.valid
  source.io.completion.ready := owner.io.sourceCompletion.ready
  owner.io.sourceCompletion.bits.taskId := source.io.completion.bits.taskId
  owner.io.sourceCompletion.bits.status := source.io.completion.bits.status
  owner.io.sourceCompletion.bits.published := source.io.completion.bits.published.pad(17)
  when(source.io.completion.fire) { sourceReport := source.io.completion.bits }
  geometry.io.task <> owner.io.geometryTask; owner.io.geometryCompletion <> geometry.io.completion
  if (exclusiveGsSequence) {
    owner.io.geometryNextSequenceExclusive.get := geometry.io.nextSequenceExclusive.get
    io.nextSequenceExclusive.get := owner.io.nextSequenceExclusive.get
  }
  geometry.io.cancel := owner.io.geometryCancel; owner.io.geometryBusy := geometry.io.busy
  owner.io.geometryDrained := geometry.io.drained; geometry.io.ownerTransportDrained := io.geometryTransportDrained
  io.out <> geometry.io.out; io.outProvenance := geometry.io.outProvenance
  io.feedback.foreach { port =>
    val scope = RegEnable(port.scope, io.task.fire)
    TransformFeedbackPipelineIO.forward(port, geometry.io.feedback.get, scope, !owner.io.busy)
  }
  owner.io.cancel := io.cancel || io.feedback.map(_.cancel).getOrElse(false.B)
  io.completion.valid := owner.io.completion.valid; owner.io.completion.ready := io.completion.ready
  io.completion.bits.patch := owner.io.completion.bits
  io.completion.bits.sourceValid := owner.io.completion.bits.sourceValid; io.completion.bits.source := sourceReport
  io.busy := owner.io.busy; io.drained := owner.io.drained
  io.sourceShared <> source.io.shared; io.sourceTexture <> source.io.texture; io.sourceTrap <> source.io.trap
  source.io.invalidate <> io.sourceInvalidate; io.sourceInvalidateDone <> source.io.invalidateDone
  if (checkedTextures) {
    io.sourceUniformMemoryRequest.get <> source.io.samplerMemoryRequest.get
    source.io.samplerMemoryResponse.get <> io.sourceUniformMemoryResponse.get
    source.io.uniformMemoryRequest.get.ready := false.B
    source.io.uniformMemoryResponse.get.valid := false.B
    source.io.uniformMemoryResponse.get.bits := 0.U.asTypeOf(source.io.uniformMemoryResponse.get.bits)
    geometry.io.textureScope.get := sourceTask.textureTask.get.namespace
  } else if (tessellationUniforms) {
    io.sourceUniformMemoryRequest.get <> source.io.uniformMemoryRequest.get
    source.io.uniformMemoryResponse.get <> io.sourceUniformMemoryResponse.get
  }
  if (groupedTexture) {
    val groups = io.textureGroups.get
    val patch = source.io.samplerGrouped.get
    val gs = geometry.io.textureGroups.get
    for (stage <- 0 until 2) {
      groups.client(stage) <> patch.client(stage)
      groups.cuMask(stage) := patch.cuMask(stage)
    }
    groups.client(2) <> gs.client(0)
    groups.cuMask(2) := gs.cuMask(0)
  }
  io.geometryShared <> geometry.io.shared; io.geometryMemoryRequest <> geometry.io.memoryRequest
  geometry.io.memoryResponse <> io.geometryMemoryResponse
  geometry.io.invalidate <> io.geometryInvalidate; io.geometryInvalidateDone <> geometry.io.invalidateDone
}

class TessellationSystemTriangleGeometryViewportTask(
    config: GpuConfig,
    p: VertexShaderStageConfig,
    w: Int,
    checkedTextures: Boolean = false
) extends Bundle {
  val source = new TessellationCuTriangleSystemTask(config, w, checkedTextures)
  val inputPatchBinding = Valid(new TessellationInputPatchBinding)
  val geometry = new TessellationGeometryPatchDispatchTask(p, w)
}
class TessellationSystemTriangleGeometryViewportCompletion(p: VertexShaderStageConfig, w: Int) extends Bundle {
  val patch = new TessellationGeometryPatchDispatchResult(p, w)

  /** Qualified original typed report; captured only on actual completion.fire. */
  val sourceValid = Bool(); val source = new TessellationCuTriangleCompletion
}

/** Real triangle TCS/TES -> raw word bridge -> GS -> clip/viewport. No old TES mapper, VS, extra CU or factory. The
  * caller supplies separately filtered tessellation and GS logical routes. Both transport predicates cover only their
  * respective owner's accepted and held-offer credits, never unrelated FS/VS or whole-system idle. Input patch binding
  * remains an explicit ownership identity even if the optional shader-visible language service is disabled.
  */
class TessellationSystemTriangleGeometryViewportPipeline(
    config: GpuConfig,
    p: VertexShaderStageConfig,
    w: Int,
    numComputeUnits: Int,
    viewport: Fp32ViewportConfig = Fp32ViewportConfig(),
    useSramBlackBoxes: Boolean = false,
    tessellationUniforms: Boolean = false,
    evaluationPatchAvailable: Boolean = false,
    tessellationInfoAvailable: Boolean = false,
    exclusiveGsSequence: Boolean = false,
    transformFeedback: Boolean = false,
    checkedTextures: Boolean = false,
    groupedTexture: Boolean = false
) extends Module {
  def this(
      config: GpuConfig,
      p: VertexShaderStageConfig,
      w: Int,
      numComputeUnits: Int,
      viewport: Fp32ViewportConfig,
      useSramBlackBoxes: Boolean,
      tessellationUniforms: Boolean,
      evaluationPatchAvailable: Boolean,
      tessellationInfoAvailable: Boolean
  ) =
    this(
      config,
      p,
      w,
      numComputeUnits,
      viewport,
      useSramBlackBoxes,
      tessellationUniforms,
      evaluationPatchAvailable,
      tessellationInfoAvailable,
      false
    )
  private val sourceCredits = TessellationGeometryTextureCredits.patch(tessellationUniforms, checkedTextures)
  private val geometryCredits = TessellationGeometryTextureCredits.geometry(checkedTextures)
  val io = IO(new Bundle {
    val textureGroups = Option.when(groupedTexture)(new NativeRgba8TextureRendererPorts(numComputeUnits, 3))
    val task = Flipped(Decoupled(new TessellationSystemTriangleGeometryViewportTask(config, p, w, checkedTextures)))
    val opened = Decoupled(UInt(2.W)); val load = Flipped(Decoupled(new TessellationPatchAccess))
    val seal = Flipped(Decoupled(Bool())); val inspect = Flipped(Decoupled(new TessellationPatchAccess))
    val reply = Decoupled(new TessellationContextReply)
    val out = Decoupled(new GeometryWindowPrimitive(p))
    val outProvenance = Valid(new TessellationGeometryViewportProvenance(w))
    val completion = Decoupled(new TessellationSystemTriangleGeometryViewportCompletion(p, w))
    val nextSequenceExclusive = if (exclusiveGsSequence) Some(Output(UInt(65.W))) else None
    val sourceShared = Flipped(
      new SharedCuGraphicsPort(
        config,
        w,
        numComputeUnits,
        geometryAvailable = true,
        tessellationAvailable = true,
        evaluationPatchAvailable = evaluationPatchAvailable,
        tessellationInfoAvailable = tessellationInfoAvailable
      )
    )
    val sourceTexture = Vec(numComputeUnits, new SharedCuTexturePort(config))
    val sourceUniformMemoryRequest =
      if (tessellationUniforms) Some(Decoupled(new ComputeMemoryRequest(config, 64, sourceCredits))) else None
    val sourceUniformMemoryResponse =
      if (tessellationUniforms) Some(Flipped(Decoupled(new ComputeMemoryResponse(64, sourceCredits)))) else None
    val sourceTrap = Decoupled(new TaggedGraphicsTrap(config, w, numComputeUnits))
    val sourceInvalidate = Flipped(Decoupled(new CacheLineInvalidate(config)))
    val sourceInvalidateDone = Decoupled(new CacheLineInvalidate(config))
    val geometryShared = Flipped(new SharedCuGraphicsPort(config, w, numComputeUnits, geometryAvailable = true))
    val geometryMemoryRequest = Decoupled(new ComputeMemoryRequest(config, 64, geometryCredits))
    val geometryMemoryResponse = Flipped(Decoupled(new ComputeMemoryResponse(64, geometryCredits)))
    val geometryInvalidate = Flipped(Decoupled(new CacheLineInvalidate(config)))
    val geometryInvalidateDone = Decoupled(new CacheLineInvalidate(config))
    val feedback = Option.when(transformFeedback)(new TransformFeedbackPipelineIO(config))
    val sourceTransportDrained = Input(Bool()); val geometryTransportDrained = Input(Bool())
    val cancel = Input(Bool()); val busy = Output(Bool()); val drained = Output(Bool())
  })
  private val source = Module(
    new TessellationCuTriangleSystemClient(
      config,
      w,
      numComputeUnits,
      tessellationUniforms,
      evaluationPatchAvailable,
      tessellationInfoAvailable,
      sixStageTexture = checkedTextures,
      groupedTexture = groupedTexture,
      useSramBlackBoxes = useSramBlackBoxes
    )
  )
  private val owner = Module(new TessellationGeometryPatchDispatch(p, w, 1, exclusiveGsSequence))
  private val geometry = Module(
    new TessellationGeometryViewportPipeline(
      config,
      p,
      w,
      numComputeUnits,
      1,
      viewport,
      useSramBlackBoxes,
      exclusiveGsSequence,
      transformFeedback,
      checkedTextures,
      groupedTexture
    )
  )
  private val sourceTask = Reg(new TessellationCuTriangleSystemTask(config, w, checkedTextures))
  private val inputBinding = Reg(Valid(new TessellationInputPatchBinding))
  private val sourceReport = Reg(new TessellationCuTriangleCompletion)
  private val feedbackCommand = io.feedback.map(_.command.valid).getOrElse(false.B)
  owner.io.task.valid := io.task.valid && !feedbackCommand
  owner.io.task.bits := io.task.bits.geometry
  io.task.ready := owner.io.task.ready && !feedbackCommand
  owner.io.tupleLegal := TessellationGeometryPatchPipelineLink.legal(
    io.task.bits.source.patch.control.patch.context.taskId,
    io.task.bits.source.patch.outputComponents,
    io.task.bits.source.uniforms,
    io.task.bits.inputPatchBinding,
    io.task.bits.geometry.link
  ) && (if (checkedTextures) SixStageTextureTaskBinding.legal(io.task.bits.source.textureTask.get) else true.B)
  when(io.task.fire) {
    sourceTask := io.task.bits.source; inputBinding := io.task.bits.inputPatchBinding
    sourceReport := 0.U.asTypeOf(sourceReport)
  }
  source.io.task.valid := owner.io.sourceTask.valid; source.io.task.bits := sourceTask
  owner.io.sourceTask.ready := source.io.task.ready
  if (tessellationInfoAvailable) source.io.inputPatchBinding.get := inputBinding
  source.io.cancel := owner.io.sourceCancel; owner.io.sourceBusy := source.io.busy
  private val uniformOffer = io.sourceUniformMemoryRequest.map(_.valid).getOrElse(false.B) ||
    io.sourceUniformMemoryResponse.map(_.valid).getOrElse(false.B)
  owner.io.sourceTransportDrained := io.sourceTransportDrained && TessellationGeometryPatchPipelineLink.offersDrained(
    source.io.shared,
    io.sourceTexture.toSeq,
    uniformOffer,
    io.sourceTrap.valid,
    io.sourceInvalidate.valid,
    io.sourceInvalidateDone.valid
  )
  io.opened <> source.io.opened; source.io.load <> io.load; source.io.seal <> io.seal
  source.io.inspect <> io.inspect; io.reply <> source.io.reply
  // Direct original TES words, before all mapping/flat. Only genuine domain
  // width padding is performed; the original tuple task ID is never replaced.
  owner.io.evaluated.valid := source.io.out.valid; source.io.out.ready := owner.io.evaluated.ready
  owner.io.evaluated.bits := 0.U.asTypeOf(owner.io.evaluated.bits)
  owner.io.evaluated.bits.taskId := source.io.out.bits.taskId
  owner.io.evaluated.bits.sequence := source.io.out.bits.sequence.pad(16)
  owner.io.evaluated.bits.point := source.io.out.bits.point
  owner.io.evaluated.bits.vertices := source.io.out.bits.vertices
  owner.io.sourceCompletion.valid := source.io.completion.valid
  source.io.completion.ready := owner.io.sourceCompletion.ready
  owner.io.sourceCompletion.bits.taskId := source.io.completion.bits.taskId
  owner.io.sourceCompletion.bits.status := source.io.completion.bits.status
  owner.io.sourceCompletion.bits.published := source.io.completion.bits.published.pad(17)
  when(source.io.completion.fire) { sourceReport := source.io.completion.bits }
  geometry.io.task <> owner.io.geometryTask; owner.io.geometryCompletion <> geometry.io.completion
  if (exclusiveGsSequence) {
    owner.io.geometryNextSequenceExclusive.get := geometry.io.nextSequenceExclusive.get
    io.nextSequenceExclusive.get := owner.io.nextSequenceExclusive.get
  }
  geometry.io.cancel := owner.io.geometryCancel; owner.io.geometryBusy := geometry.io.busy
  owner.io.geometryDrained := geometry.io.drained; geometry.io.ownerTransportDrained := io.geometryTransportDrained
  io.out <> geometry.io.out; io.outProvenance := geometry.io.outProvenance
  io.feedback.foreach { port =>
    val scope = RegEnable(port.scope, io.task.fire)
    TransformFeedbackPipelineIO.forward(port, geometry.io.feedback.get, scope, !owner.io.busy)
  }
  owner.io.cancel := io.cancel || io.feedback.map(_.cancel).getOrElse(false.B)
  io.completion.valid := owner.io.completion.valid; owner.io.completion.ready := io.completion.ready
  io.completion.bits.patch := owner.io.completion.bits
  io.completion.bits.sourceValid := owner.io.completion.bits.sourceValid; io.completion.bits.source := sourceReport
  io.busy := owner.io.busy; io.drained := owner.io.drained
  io.sourceShared <> source.io.shared; io.sourceTexture <> source.io.texture; io.sourceTrap <> source.io.trap
  source.io.invalidate <> io.sourceInvalidate; io.sourceInvalidateDone <> source.io.invalidateDone
  if (checkedTextures) {
    io.sourceUniformMemoryRequest.get <> source.io.samplerMemoryRequest.get
    source.io.samplerMemoryResponse.get <> io.sourceUniformMemoryResponse.get
    source.io.uniformMemoryRequest.get.ready := false.B
    source.io.uniformMemoryResponse.get.valid := false.B
    source.io.uniformMemoryResponse.get.bits := 0.U.asTypeOf(source.io.uniformMemoryResponse.get.bits)
    geometry.io.textureScope.get := sourceTask.textureTask.get.namespace
  } else if (tessellationUniforms) {
    io.sourceUniformMemoryRequest.get <> source.io.uniformMemoryRequest.get
    source.io.uniformMemoryResponse.get <> io.sourceUniformMemoryResponse.get
  }
  if (groupedTexture) {
    val groups = io.textureGroups.get
    val patch = source.io.samplerGrouped.get
    val gs = geometry.io.textureGroups.get
    for (stage <- 0 until 2) {
      groups.client(stage) <> patch.client(stage)
      groups.cuMask(stage) := patch.cuMask(stage)
    }
    groups.client(2) <> gs.client(0)
    groups.cuMask(2) := gs.cuMask(0)
  }
  io.geometryShared <> geometry.io.shared; io.geometryMemoryRequest <> geometry.io.memoryRequest
  geometry.io.memoryResponse <> io.geometryMemoryResponse
  geometry.io.invalidate <> io.geometryInvalidate; io.geometryInvalidateDone <> geometry.io.invalidateDone
}

class TessellationSystemQuadGeometryViewportTask(
    config: GpuConfig,
    p: VertexShaderStageConfig,
    w: Int,
    checkedTextures: Boolean = false
) extends Bundle {
  val source = new TessellationCuQuadSystemTask(config, w, checkedTextures)
  val inputPatchBinding = Valid(new TessellationInputPatchBinding)
  val geometry = new TessellationGeometryPatchDispatchTask(p, w)
}
class TessellationSystemQuadGeometryViewportCompletion(p: VertexShaderStageConfig, w: Int) extends Bundle {
  val patch = new TessellationGeometryPatchDispatchResult(p, w)

  /** Qualified original typed report; captured only on actual completion.fire. */
  val sourceValid = Bool(); val source = new TessellationCuQuadCompletion
}

/** Real quad TCS/TES -> raw word bridge -> GS -> clip/viewport. No old TES mapper, VS, extra CU or factory. The caller
  * supplies separately filtered tessellation and GS logical routes. Both transport predicates cover only their
  * respective owner's accepted and held-offer credits, never unrelated FS/VS or whole-system idle. Input patch binding
  * remains an explicit ownership identity even if the optional shader-visible language service is disabled.
  */
class TessellationSystemQuadGeometryViewportPipeline(
    config: GpuConfig,
    p: VertexShaderStageConfig,
    w: Int,
    numComputeUnits: Int,
    viewport: Fp32ViewportConfig = Fp32ViewportConfig(),
    useSramBlackBoxes: Boolean = false,
    tessellationUniforms: Boolean = false,
    evaluationPatchAvailable: Boolean = false,
    tessellationInfoAvailable: Boolean = false,
    exclusiveGsSequence: Boolean = false,
    transformFeedback: Boolean = false,
    checkedTextures: Boolean = false,
    groupedTexture: Boolean = false
) extends Module {
  def this(
      config: GpuConfig,
      p: VertexShaderStageConfig,
      w: Int,
      numComputeUnits: Int,
      viewport: Fp32ViewportConfig,
      useSramBlackBoxes: Boolean,
      tessellationUniforms: Boolean,
      evaluationPatchAvailable: Boolean,
      tessellationInfoAvailable: Boolean
  ) =
    this(
      config,
      p,
      w,
      numComputeUnits,
      viewport,
      useSramBlackBoxes,
      tessellationUniforms,
      evaluationPatchAvailable,
      tessellationInfoAvailable,
      false
    )
  private val sourceCredits = TessellationGeometryTextureCredits.patch(tessellationUniforms, checkedTextures)
  private val geometryCredits = TessellationGeometryTextureCredits.geometry(checkedTextures)
  val io = IO(new Bundle {
    val textureGroups = Option.when(groupedTexture)(new NativeRgba8TextureRendererPorts(numComputeUnits, 3))
    val task = Flipped(Decoupled(new TessellationSystemQuadGeometryViewportTask(config, p, w, checkedTextures)))
    val opened = Decoupled(UInt(2.W)); val load = Flipped(Decoupled(new TessellationPatchAccess))
    val seal = Flipped(Decoupled(Bool())); val inspect = Flipped(Decoupled(new TessellationPatchAccess))
    val reply = Decoupled(new TessellationContextReply)
    val out = Decoupled(new GeometryWindowPrimitive(p))
    val outProvenance = Valid(new TessellationGeometryViewportProvenance(w))
    val completion = Decoupled(new TessellationSystemQuadGeometryViewportCompletion(p, w))
    val nextSequenceExclusive = if (exclusiveGsSequence) Some(Output(UInt(65.W))) else None
    val sourceShared = Flipped(
      new SharedCuGraphicsPort(
        config,
        w,
        numComputeUnits,
        geometryAvailable = true,
        tessellationAvailable = true,
        evaluationPatchAvailable = evaluationPatchAvailable,
        tessellationInfoAvailable = tessellationInfoAvailable
      )
    )
    val sourceTexture = Vec(numComputeUnits, new SharedCuTexturePort(config))
    val sourceUniformMemoryRequest =
      if (tessellationUniforms) Some(Decoupled(new ComputeMemoryRequest(config, 64, sourceCredits))) else None
    val sourceUniformMemoryResponse =
      if (tessellationUniforms) Some(Flipped(Decoupled(new ComputeMemoryResponse(64, sourceCredits)))) else None
    val sourceTrap = Decoupled(new TaggedGraphicsTrap(config, w, numComputeUnits))
    val sourceInvalidate = Flipped(Decoupled(new CacheLineInvalidate(config)))
    val sourceInvalidateDone = Decoupled(new CacheLineInvalidate(config))
    val geometryShared = Flipped(new SharedCuGraphicsPort(config, w, numComputeUnits, geometryAvailable = true))
    val geometryMemoryRequest = Decoupled(new ComputeMemoryRequest(config, 64, geometryCredits))
    val geometryMemoryResponse = Flipped(Decoupled(new ComputeMemoryResponse(64, geometryCredits)))
    val geometryInvalidate = Flipped(Decoupled(new CacheLineInvalidate(config)))
    val geometryInvalidateDone = Decoupled(new CacheLineInvalidate(config))
    val feedback = Option.when(transformFeedback)(new TransformFeedbackPipelineIO(config))
    val sourceTransportDrained = Input(Bool()); val geometryTransportDrained = Input(Bool())
    val cancel = Input(Bool()); val busy = Output(Bool()); val drained = Output(Bool())
  })
  private val source = Module(
    new TessellationCuQuadSystemClient(
      config,
      w,
      numComputeUnits,
      tessellationUniforms,
      evaluationPatchAvailable,
      tessellationInfoAvailable,
      sixStageTexture = checkedTextures,
      groupedTexture = groupedTexture,
      useSramBlackBoxes = useSramBlackBoxes
    )
  )
  private val owner = Module(new TessellationGeometryPatchDispatch(p, w, 2, exclusiveGsSequence))
  private val geometry = Module(
    new TessellationGeometryViewportPipeline(
      config,
      p,
      w,
      numComputeUnits,
      2,
      viewport,
      useSramBlackBoxes,
      exclusiveGsSequence,
      transformFeedback,
      checkedTextures,
      groupedTexture
    )
  )
  private val sourceTask = Reg(new TessellationCuQuadSystemTask(config, w, checkedTextures))
  private val inputBinding = Reg(Valid(new TessellationInputPatchBinding))
  private val sourceReport = Reg(new TessellationCuQuadCompletion)
  private val feedbackCommand = io.feedback.map(_.command.valid).getOrElse(false.B)
  owner.io.task.valid := io.task.valid && !feedbackCommand
  owner.io.task.bits := io.task.bits.geometry
  io.task.ready := owner.io.task.ready && !feedbackCommand
  owner.io.tupleLegal := TessellationGeometryPatchPipelineLink.legal(
    io.task.bits.source.patch.control.patch.context.taskId,
    io.task.bits.source.patch.outputComponents,
    io.task.bits.source.uniforms,
    io.task.bits.inputPatchBinding,
    io.task.bits.geometry.link
  ) && (if (checkedTextures) SixStageTextureTaskBinding.legal(io.task.bits.source.textureTask.get) else true.B)
  when(io.task.fire) {
    sourceTask := io.task.bits.source; inputBinding := io.task.bits.inputPatchBinding
    sourceReport := 0.U.asTypeOf(sourceReport)
  }
  source.io.task.valid := owner.io.sourceTask.valid; source.io.task.bits := sourceTask
  owner.io.sourceTask.ready := source.io.task.ready
  if (tessellationInfoAvailable) source.io.inputPatchBinding.get := inputBinding
  source.io.cancel := owner.io.sourceCancel; owner.io.sourceBusy := source.io.busy
  private val uniformOffer = io.sourceUniformMemoryRequest.map(_.valid).getOrElse(false.B) ||
    io.sourceUniformMemoryResponse.map(_.valid).getOrElse(false.B)
  owner.io.sourceTransportDrained := io.sourceTransportDrained && TessellationGeometryPatchPipelineLink.offersDrained(
    source.io.shared,
    io.sourceTexture.toSeq,
    uniformOffer,
    io.sourceTrap.valid,
    io.sourceInvalidate.valid,
    io.sourceInvalidateDone.valid
  )
  io.opened <> source.io.opened; source.io.load <> io.load; source.io.seal <> io.seal
  source.io.inspect <> io.inspect; io.reply <> source.io.reply
  // Direct original TES words, before all mapping/flat. Only genuine domain
  // width padding is performed; the original tuple task ID is never replaced.
  owner.io.evaluated.valid := source.io.out.valid; source.io.out.ready := owner.io.evaluated.ready
  owner.io.evaluated.bits := 0.U.asTypeOf(owner.io.evaluated.bits)
  owner.io.evaluated.bits.taskId := source.io.out.bits.taskId
  owner.io.evaluated.bits.sequence := source.io.out.bits.sequence.pad(16)
  owner.io.evaluated.bits.point := source.io.out.bits.point
  owner.io.evaluated.bits.vertices := source.io.out.bits.vertices
  owner.io.sourceCompletion.valid := source.io.completion.valid
  source.io.completion.ready := owner.io.sourceCompletion.ready
  owner.io.sourceCompletion.bits.taskId := source.io.completion.bits.taskId
  owner.io.sourceCompletion.bits.status := source.io.completion.bits.status
  owner.io.sourceCompletion.bits.published := source.io.completion.bits.published.pad(17)
  when(source.io.completion.fire) { sourceReport := source.io.completion.bits }
  geometry.io.task <> owner.io.geometryTask; owner.io.geometryCompletion <> geometry.io.completion
  if (exclusiveGsSequence) {
    owner.io.geometryNextSequenceExclusive.get := geometry.io.nextSequenceExclusive.get
    io.nextSequenceExclusive.get := owner.io.nextSequenceExclusive.get
  }
  geometry.io.cancel := owner.io.geometryCancel; owner.io.geometryBusy := geometry.io.busy
  owner.io.geometryDrained := geometry.io.drained; geometry.io.ownerTransportDrained := io.geometryTransportDrained
  io.out <> geometry.io.out; io.outProvenance := geometry.io.outProvenance
  io.feedback.foreach { port =>
    val scope = RegEnable(port.scope, io.task.fire)
    TransformFeedbackPipelineIO.forward(port, geometry.io.feedback.get, scope, !owner.io.busy)
  }
  owner.io.cancel := io.cancel || io.feedback.map(_.cancel).getOrElse(false.B)
  io.completion.valid := owner.io.completion.valid; owner.io.completion.ready := io.completion.ready
  io.completion.bits.patch := owner.io.completion.bits
  io.completion.bits.sourceValid := owner.io.completion.bits.sourceValid; io.completion.bits.source := sourceReport
  io.busy := owner.io.busy; io.drained := owner.io.drained
  io.sourceShared <> source.io.shared; io.sourceTexture <> source.io.texture; io.sourceTrap <> source.io.trap
  source.io.invalidate <> io.sourceInvalidate; io.sourceInvalidateDone <> source.io.invalidateDone
  if (checkedTextures) {
    io.sourceUniformMemoryRequest.get <> source.io.samplerMemoryRequest.get
    source.io.samplerMemoryResponse.get <> io.sourceUniformMemoryResponse.get
    source.io.uniformMemoryRequest.get.ready := false.B
    source.io.uniformMemoryResponse.get.valid := false.B
    source.io.uniformMemoryResponse.get.bits := 0.U.asTypeOf(source.io.uniformMemoryResponse.get.bits)
    geometry.io.textureScope.get := sourceTask.textureTask.get.namespace
  } else if (tessellationUniforms) {
    io.sourceUniformMemoryRequest.get <> source.io.uniformMemoryRequest.get
    source.io.uniformMemoryResponse.get <> io.sourceUniformMemoryResponse.get
  }
  if (groupedTexture) {
    val groups = io.textureGroups.get
    val patch = source.io.samplerGrouped.get
    val gs = geometry.io.textureGroups.get
    for (stage <- 0 until 2) {
      groups.client(stage) <> patch.client(stage)
      groups.cuMask(stage) := patch.cuMask(stage)
    }
    groups.client(2) <> gs.client(0)
    groups.cuMask(2) := gs.cuMask(0)
  }
  io.geometryShared <> geometry.io.shared; io.geometryMemoryRequest <> geometry.io.memoryRequest
  geometry.io.memoryResponse <> io.geometryMemoryResponse
  geometry.io.invalidate <> io.geometryInvalidate; io.geometryInvalidateDone <> geometry.io.invalidateDone
}
