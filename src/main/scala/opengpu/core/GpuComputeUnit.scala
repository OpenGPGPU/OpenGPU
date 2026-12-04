package opengpu.core
import opengpu.graphics.tessellation._

import chisel3._
import chisel3.util._
import opengpu.config.GpuConfig
import opengpu.core.backend.{FpuFlags, VectorCommitRequest, VectorTextureRequest}
import opengpu.core.backend.issue.{ScalarIssuedInstruction, VectorIssuedInstruction}
import opengpu.core.backend.register.{FpuRegisterWrite, ScalarRegisterWrite, VectorRegisterWrite}
import opengpu.core.execute.control.{SimtBranchRequest, SimtPath}
import opengpu.core.frontend.{InstructionFetchRequest, InstructionFetchResponse}
import opengpu.core.frontend.decode.FpuDecodeResponse
import opengpu.core.memory._
import opengpu.core.system.{WarpSystemControl, WorkgroupBarrierController}
import opengpu.core.trap.CoreTrapEvent
import opengpu.dispatch.{KernelCompletion, KernelLaunch, SingleCuKernelController}
import opengpu.core.backend.writeback.ScalarCommitRequest
import opengpu.graphics.{
  FragmentInterpolationCuPort,
  FragmentInterpolationOpcode,
  FragmentInterpolationProgram,
  FragmentInterpolationQueryStatus,
  FragmentInterpolationVectorAccess
}

/** Geometry kernels use exactly one work-item and one workgroup. */
private class GeometryKernelContract extends Module {
  val io = IO(new Bundle { val accepted = Input(Bool()); val enabled = Input(Bool()); val single = Input(Bool()) })
  when(io.accepted && io.enabled) { assert(io.single, "geometry invocation requires one work-item and one workgroup") }
}
private class TessellationKernelContract extends Module {
  val io = IO(new Bundle {
    val accepted = Input(Bool()); val enabled = Input(Bool()); val legal = Input(Bool())
    val completion = Input(Bool()); val busy = Input(Bool())
  })
  when(io.accepted && io.enabled) {
    assert(io.legal, "patch task requires one fully resident one-dimensional workgroup of at most 32 invocations")
  }
  when(io.completion) { assert(!io.busy, "patch instruction escaped kernel completion") }
}

/** Keep the TES launch assertion on this module's ports so hierarchical simulation retains it without reaching into a
  * compiled CU's internals.
  */
class TessellationEvaluationKernelContract extends Module {
  val io = IO(new Bundle {
    val accepted = Input(Bool()); val bound = Input(Bool())
    val geometry = Input(Bool()); val single = Input(Bool())
  })
  when(io.accepted && io.bound) {
    assert(io.geometry && io.single, "TES patch binding requires actual single-invocation geometry launch")
  }
}

/** One usable compute unit: kernel dispatch, context initialization, core execution, and instruction-driven warp/kernel
  * completion.
  */
class GpuComputeUnit(
    config: GpuConfig = GpuConfig(),
    useBlackBoxes: Boolean = false,
    enableFpuBackend: Boolean = false,
    instructionCacheSets: Int = 64,
    instructionCacheWays: Int = 2,
    instructionCacheMissEntries: Int = 4,
    vectorCacheSets: Int = 64,
    vectorCacheWays: Int = 2,
    finishOnTrap: Boolean = false,
    shaderPayload: Option[opengpu.graphics.ShaderPayloadConfig] = None,
    executionLimits: Boolean = false,
    gridSlices: Boolean = false,
    textureAvailable: Boolean = true,
    taskTextureAvailability: Boolean = false,
    // Native adapters have no external scalar-FP completion service.
    nativeExecutionProfile: Boolean = false,
    nativeResourcesAvailable: Boolean = true,
    nativeUniformsAvailable: Boolean = false,
    imageAvailable: Boolean = false,
    storageAvailable: Boolean = false,
    computeUniformAvailable: Boolean = false,
    geometryAvailable: Boolean = false,
    computeTextureAvailable: Boolean = false,
    atomicCounterAvailable: Boolean = false,
    tessellationAvailable: Boolean = false,
    imageAtomicAvailable: Boolean = false,
    storageAtomicAvailable: Boolean = false,
    evaluationPatchAvailable: Boolean = false,
    tessellationInfoAvailable: Boolean = false,
    checkedComputeTextures: Boolean = false,
    fragmentInterpolationAvailable: Boolean = false
) extends Module {
  // Preserve the previous full JVM constructor for frozen default-off callers.
  def this(
      config: GpuConfig,
      useBlackBoxes: Boolean,
      enableFpuBackend: Boolean,
      instructionCacheSets: Int,
      instructionCacheWays: Int,
      instructionCacheMissEntries: Int,
      vectorCacheSets: Int,
      vectorCacheWays: Int,
      finishOnTrap: Boolean,
      shaderPayload: Option[opengpu.graphics.ShaderPayloadConfig],
      executionLimits: Boolean,
      gridSlices: Boolean,
      textureAvailable: Boolean,
      taskTextureAvailability: Boolean,
      nativeExecutionProfile: Boolean,
      nativeResourcesAvailable: Boolean,
      nativeUniformsAvailable: Boolean,
      imageAvailable: Boolean,
      storageAvailable: Boolean,
      computeUniformAvailable: Boolean,
      geometryAvailable: Boolean,
      computeTextureAvailable: Boolean,
      atomicCounterAvailable: Boolean,
      tessellationAvailable: Boolean,
      imageAtomicAvailable: Boolean,
      storageAtomicAvailable: Boolean,
      evaluationPatchAvailable: Boolean
  ) =
    this(
      config,
      useBlackBoxes,
      enableFpuBackend,
      instructionCacheSets,
      instructionCacheWays,
      instructionCacheMissEntries,
      vectorCacheSets,
      vectorCacheWays,
      finishOnTrap,
      shaderPayload,
      executionLimits,
      gridSlices,
      textureAvailable,
      taskTextureAvailability,
      nativeExecutionProfile,
      nativeResourcesAvailable,
      nativeUniformsAvailable,
      imageAvailable,
      storageAvailable,
      computeUniformAvailable,
      geometryAvailable,
      computeTextureAvailable,
      atomicCounterAvailable,
      tessellationAvailable,
      imageAtomicAvailable,
      storageAtomicAvailable,
      evaluationPatchAvailable,
      false
    )

  require(
    !storageAtomicAvailable || (storageAvailable && finishOnTrap),
    "storage atomics require storage execution and fault retirement"
  )
  require(
    !imageAtomicAvailable || (imageAvailable && finishOnTrap),
    "image atomics require image execution and fault retirement"
  )
  require(!executionLimits || finishOnTrap, "execution limits require fault retirement")
  require(!computeUniformAvailable || taskTextureAvailability, "compute uniform execution requires task ownership")
  require(!computeTextureAvailable || taskTextureAvailability, "compute texture execution requires task ownership")
  require(
    !tessellationAvailable || (finishOnTrap && config.warps >= 2 && isPow2(config.warps) && config.lanes <= 32),
    "tessellation patch access requires fault retirement and a supported warp shape"
  )
  require(
    !evaluationPatchAvailable || (geometryAvailable && finishOnTrap),
    "TES patch reads require geometry ownership and fault retirement"
  )
  require(!tessellationInfoAvailable || finishOnTrap, "tessellation language reads require fault retirement")
  require(
    !fragmentInterpolationAvailable || (finishOnTrap && config.enableVector),
    "fragment interpolation requires SIMT fault retirement"
  )
  val io = IO(new Bundle {
    val fragmentInterpolationVersion = Option.when(fragmentInterpolationAvailable)(Input(UInt(8.W)))
    val fragmentInterpolation =
      Option.when(fragmentInterpolationAvailable)(Flipped(new FragmentInterpolationCuPort(config)))
    val tessellationTask =
      if (tessellationInfoAvailable) Some(Input(Valid(new TessellationShaderTaskBinding))) else None
    val tessellationInfoCancel = if (tessellationInfoAvailable) Some(Input(Bool())) else None
    val tessellationInfoLease = if (tessellationInfoAvailable) Some(Output(Bool())) else None

    /** Sampler ownership for the kernel accepted on this edge. */
    val textureEnabled = if (taskTextureAvailability) Some(Input(Bool())) else None
    val nativeResourcesEnabled = if (taskTextureAvailability) Some(Input(Bool())) else None
    val uniformResourcesEnabled = if (taskTextureAvailability) Some(Input(Bool())) else None
    val images = if (imageAvailable) Some(Input(new opengpu.graphics.ShaderImageTask)) else None
    val imageCancel = if (imageAvailable) Some(Input(Bool())) else None
    val computeUniform = if (computeUniformAvailable) Some(Input(new ComputeUniformTask)) else None
    val computeUniformCancel = if (computeUniformAvailable) Some(Input(Bool())) else None
    val computeUniformLease = if (computeUniformAvailable) Some(Output(Bool())) else None
    val evaluationPatchBinding =
      if (evaluationPatchAvailable) Some(Input(Valid(new TessellationEvaluationPatchBinding))) else None
    val evaluationPatchRequest =
      if (evaluationPatchAvailable) Some(Decoupled(new TessellationEvaluationPatchRequest(config))) else None
    val evaluationPatchResult =
      if (evaluationPatchAvailable)
        Some(Flipped(Decoupled(new TessellationWarpPatchResult(config.warps, config.lanes))))
      else None
    val evaluationPatchCancel = if (evaluationPatchAvailable) Some(Input(Bool())) else None
    val evaluationPatchLease = if (evaluationPatchAvailable) Some(Output(Bool())) else None
    val geometryEnabled = if (geometryAvailable) Some(Input(Bool())) else None
    val tessellationEnabled = if (tessellationAvailable) Some(Input(Bool())) else None
    val tessellationBases = if (tessellationAvailable) Some(Input(Vec(config.warps, UInt(5.W)))) else None
    val tessellationCancel = if (tessellationAvailable) Some(Input(Bool())) else None
    val tessellationTerminal = if (tessellationAvailable) Some(Input(Bool())) else None
    val tessellationRequest =
      if (tessellationAvailable)
        Some(Decoupled(new opengpu.graphics.tessellation.TessellationWarpPatchRequest(config.warps, config.lanes)))
      else None
    val tessellationResult =
      if (tessellationAvailable)
        Some(
          Flipped(Decoupled(new opengpu.graphics.tessellation.TessellationWarpPatchResult(config.warps, config.lanes)))
        )
      else None
    val tessellationPark =
      if (tessellationAvailable)
        Some(Decoupled(new opengpu.graphics.tessellation.TessellationWarpPark(config.warps, config.lanes)))
      else None
    val tessellationResume =
      if (tessellationAvailable)
        Some(Flipped(Decoupled(new opengpu.graphics.tessellation.TessellationWarpResume(config.warps))))
      else None
    val tessellationFinish = if (tessellationAvailable) Some(Decoupled(UInt(5.W))) else None
    val tessellationLease = if (tessellationAvailable) Some(Output(Bool())) else None
    val geometryTask = if (geometryAvailable) Some(Input(new opengpu.graphics.GeometryInvocationLaunch)) else None
    val geometryCancel = if (geometryAvailable) Some(Input(Bool())) else None
    val geometryEvent = if (geometryAvailable) Some(Decoupled(new opengpu.graphics.GeometryOutputCommand)) else None
    val geometryLease = if (geometryAvailable) Some(Output(Bool())) else None
    val computeTexture = if (computeTextureAvailable) Some(Input(new ComputeTextureTask)) else None
    val computeTextureCancel = if (computeTextureAvailable) Some(Input(Bool())) else None
    val computeTextureLease = if (computeTextureAvailable) Some(Output(Bool())) else None
    val atomicCounter = if (atomicCounterAvailable) Some(Input(new AtomicCounterTask)) else None
    val atomicCounterCancel = if (atomicCounterAvailable) Some(Input(Bool())) else None
    val atomicCounterLease = if (atomicCounterAvailable) Some(Output(Bool())) else None
    val storage = if (storageAvailable) Some(Input(new StorageTask)) else None
    val storageCancel = if (storageAvailable) Some(Input(Bool())) else None
    val storageLease = if (storageAvailable) Some(Output(Bool())) else None

    /** Parent must retain image descriptor publication and VM/coherence ownership while asserted. */
    val imageLease = if (imageAvailable) Some(Output(Bool())) else None
    val execution = if (executionLimits) Some(Input(new opengpu.core.frontend.ShaderExecutionControl)) else None
    val kernel = Flipped(Decoupled(new KernelLaunch(config)))
    val gridSlice = if (gridSlices) Some(Input(new opengpu.dispatch.KernelGridSlice)) else None
    val completion = Decoupled(new KernelCompletion)

    val memoryRequest = Decoupled(
      new ComputeMemoryRequest(
        config,
        64,
        if (storageAvailable || computeUniformAvailable || computeTextureAvailable || atomicCounterAvailable) 16
        else if (imageAvailable) 8
        else 4
      )
    )
    val memoryResponse = Flipped(
      Decoupled(
        new ComputeMemoryResponse(
          64,
          if (storageAvailable || computeUniformAvailable || computeTextureAvailable || atomicCounterAvailable) 16
          else if (imageAvailable) 8
          else 4
        )
      )
    )
    val invalidateInstructionCache = Input(Bool())
    val instructionSatp = Input(UInt(32.W))
    val instructionTlbFlush = Flipped(Valid(new VectorTlbFlush(config)))
    val vectorSatp = Input(UInt(32.W))
    val payload = shaderPayload.map(p => new ShaderPayloadAccessPort(config, p))
    val vectorTlbFlush = Flipped(Valid(new VectorTlbFlush(config)))

    val fpu = Decoupled(new FpuDecodeResponse(config))
    val vector = Decoupled(new VectorIssuedInstruction(config))
    val memory = Decoupled(new ScalarIssuedInstruction(config))
    val trap = Decoupled(new CoreTrapEvent(config))
    val simtBranch = Flipped(Decoupled(new SimtBranchRequest(config)))

    val committedWriteback = Valid(new ScalarRegisterWrite(config))
    val committedVectorWriteback = Valid(new VectorRegisterWrite(config))
    val committedFpuWriteback = Valid(new FpuRegisterWrite(config))
    val committedFpuFlags = Valid(new FpuFlags(config))
    val committedFpuIntegerWriteback = Valid(new ScalarRegisterWrite(config))
    val active = Output(UInt(config.warps.W))
    val blocked = Output(UInt(config.warps.W))
    val barrierWaiting = Output(UInt(config.warps.W))
    val l1Invalidate = Flipped(Decoupled(new CacheLineInvalidate(config)))
    val l1InvalidateDone = Decoupled(new CacheLineInvalidate(config))
    val globalAtomicRequest = Decoupled(new SharedAtomicRequest(config))
    val globalAtomicResponse = Flipped(Decoupled(new SharedAtomicResponse(config)))

    /** tex.sample execute-side handoff + writeback (graphics TexSampleUnit). */
    val texSample = Decoupled(new ScalarIssuedInstruction(config))
    val texWriteback = Flipped(Decoupled(new ScalarCommitRequest(config)))

    /** Per-lane vtex.sample execute-side handoff + vector writeback. */
    val vectorTexSample = Decoupled(new VectorTextureRequest(config))
    val vectorTexWriteback =
      Flipped(Decoupled(new VectorCommitRequest(config)))
  })

  private val controller = Module(new SingleCuKernelController(config, gridSlices))
  private val core = Module(
    new GpuComputeUnitCore(
      config,
      useBlackBoxes,
      enableFpuBackend,
      vectorCacheSets,
      vectorCacheWays,
      shaderPayload,
      nativeExecutionProfile = executionLimits || nativeExecutionProfile,
      textureAvailable = textureAvailable,
      taskTextureAvailability = taskTextureAvailability,
      nativeResourcesAvailable = nativeResourcesAvailable,
      nativeUniformsAvailable = nativeUniformsAvailable || computeUniformAvailable,
      imageAvailable = imageAvailable,
      storageAvailable = storageAvailable,
      computeUniformAvailable = computeUniformAvailable,
      geometryAvailable = geometryAvailable,
      computeTextureAvailable = computeTextureAvailable,
      atomicCounterAvailable = atomicCounterAvailable,
      tessellationAvailable = tessellationAvailable,
      imageAtomicAvailable = imageAtomicAvailable,
      storageAtomicAvailable = storageAtomicAvailable,
      evaluationPatchAvailable = evaluationPatchAvailable,
      tessellationInfoAvailable = tessellationInfoAvailable,
      fragmentInterpolationAvailable = fragmentInterpolationAvailable
    )
  )
  if (taskTextureAvailability) {
    val enabled = RegInit(false.B)
    when(io.kernel.fire) { enabled := io.textureEnabled.get }
    core.io.textureEnabled.get := enabled
    val nativeEnabled = RegInit(false.B)
    when(io.kernel.fire) { nativeEnabled := io.nativeResourcesEnabled.get }
    core.io.nativeResourcesEnabled.get := nativeEnabled
    val uniformsEnabled = RegInit(false.B)
    when(io.kernel.fire) {
      uniformsEnabled := io.uniformResourcesEnabled.get || computeUniformAvailable.B && io.computeUniform
        .map(_.enabled)
        .getOrElse(false.B)
    }
    core.io.uniformResourcesEnabled.get := uniformsEnabled
  }
  shaderPayload.foreach(_ => core.io.payload.get <> io.payload.get)
  private val tessellationInfoTrap = WireDefault(false.B)
  private val tessellationInfoService =
    if (tessellationInfoAvailable) Some(Module(new TessellationScalarInfoWorker(config))) else None
  private val tessellationInfoBusy = tessellationInfoService.map(_.io.busy).getOrElse(false.B)
  tessellationInfoService.foreach { service =>
    // Capture the original language binding only on actual kernel acceptance.
    service.io.start.valid := io.kernel.fire && io.tessellationTask.get.valid
    service.io.start.bits := io.tessellationTask.get.bits
    service.io.warpStart.valid := core.io.launch.fire
    service.io.warpStart.bits := core.io.launch.bits.warpId
    service.io.end := io.completion.fire
    service.io.cancel := io.tessellationInfoCancel.get || tessellationInfoTrap ||
      (controller.io.completion.valid && !core.io.active.orR)
    core.io.tessellationInfoEnabled.get := service.io.enabled
    io.tessellationInfoLease.get := service.io.active
  }
  private val evaluationService =
    if (evaluationPatchAvailable) Some(Module(new TessellationEvaluationVectorAccess(config))) else None
  private val evaluationBusy = evaluationService.map(_.io.busy).getOrElse(false.B)
  private val graphicsKernelRetired = controller.io.completion.valid && !core.io.active.orR
  evaluationService.foreach { service =>
    service.io.start.valid := io.kernel.fire && io.evaluationPatchBinding.get.valid
    service.io.start.bits := io.evaluationPatchBinding.get.bits
    service.io.end := io.completion.fire
    service.io.warpStart.valid := core.io.launch.fire; service.io.warpStart.bits := core.io.launch.bits.warpId
    service.io.cancel := io.evaluationPatchCancel.get || graphicsKernelRetired
    core.io.evaluationPatchEnabled.get := service.io.enabled
    io.evaluationPatchRequest.get <> service.io.request; service.io.result <> io.evaluationPatchResult.get
    io.evaluationPatchLease.get := service.io.enabled
    val contract = Module(new TessellationEvaluationKernelContract)
    contract.io.accepted := io.kernel.fire; contract.io.bound := io.evaluationPatchBinding.get.valid
    contract.io.geometry := io.geometryEnabled.get
    contract.io.single := io.kernel.bits.gridSize.map(_ === 1.U).reduce(_ && _) &&
      io.kernel.bits.localSize.map(_ === 1.U).reduce(_ && _)
  }
  private val interpolationService = Option.when(fragmentInterpolationAvailable)(
    Module(new FragmentInterpolationVectorAccess(config))
  )
  private val interpolationBusy = interpolationService.map(_.io.busy).getOrElse(false.B)
  interpolationService.foreach { service =>
    service.io.start := io.kernel.fire && FragmentInterpolationProgram.legal(
      config,
      io.fragmentInterpolationVersion.get,
      io.kernel.bits
    )
    service.io.end := io.completion.fire
    service.io.warpStart.valid := core.io.launch.fire
    service.io.warpStart.bits.warp := core.io.launch.bits.warpId
    service.io.warpStart.bits.mask := core.io.launch.bits.activeMask
    service.io.warpStart.bits.localInvocationBase := controller.io.launchLocalLinearBase
    service.io.cancel := io.fragmentInterpolation.get.cancel || graphicsKernelRetired
    core.io.fragmentInterpolationEnabled.get := service.io.enabled
    io.fragmentInterpolation.get.request <> service.io.request
    service.io.reply <> io.fragmentInterpolation.get.reply
  }
  private val tessellationControlBusy = WireDefault(false.B)
  private val tessellationService =
    if (tessellationAvailable) Some(Module(new opengpu.graphics.tessellation.TessellationControlVectorAccess(config)))
    else None
  private val tessellationEnabled = if (tessellationAvailable) Some(RegInit(false.B)) else None
  private val tessellationBases = if (tessellationAvailable) Some(Reg(Vec(config.warps, UInt(5.W)))) else None
  tessellationService.foreach { service =>
    val contract = Module(new TessellationKernelContract)
    contract.io.accepted := io.kernel.fire; contract.io.enabled := io.tessellationEnabled.get
    contract.io.legal := io.kernel.bits.gridSize.map(_ === 1.U).reduce(_ && _) &&
      io.kernel.bits.localSize(0) > 0.U && io.kernel.bits.localSize(0) <= 32.U &&
      io.kernel.bits.localSize(0) <= (config.lanes * config.warps).U &&
      io.kernel.bits.localSize(1) === 1.U && io.kernel.bits.localSize(2) === 1.U
    contract.io.completion := io.completion.valid; contract.io.busy := service.io.busy || tessellationControlBusy
    when(io.completion.fire) { tessellationEnabled.get := false.B }
    when(io.kernel.fire) {
      tessellationEnabled.get := io.tessellationEnabled.get; tessellationBases.get := io.tessellationBases.get
    }
    core.io.tessellationEnabled.get := tessellationEnabled.get
    service.io.kernelStart := io.kernel.fire; service.io.warpStart.valid := core.io.launch.fire
    service.io.warpStart.bits := core.io.launch.bits.warpId
    service.io.cancel := io.tessellationCancel.get; service.io.terminal := io.tessellationTerminal.get
    io.tessellationRequest.get <> service.io.request; service.io.result <> io.tessellationResult.get
    io.tessellationLease.get := tessellationEnabled.get
  }
  private val image =
    if (imageAvailable)
      Some(Module(new opengpu.graphics.ShaderImageCuService(config, atomicAvailable = imageAtomicAvailable)))
    else None
  image.foreach { service =>
    service.io.kernelStart := io.kernel.fire; service.io.task := io.images.get
    service.io.kernelCompletion := io.completion.valid
    service.io.warpStart.valid := core.io.launch.fire
    service.io.warpStart.bits := core.io.launch.bits.warpId
    service.io.satp := io.vectorSatp; service.io.flush := io.vectorTlbFlush
    service.io.cancel := io.imageCancel.get
    core.io.imageEnabled.get := service.io.enabled
    if (imageAtomicAvailable) {
      core.io.imageAtomicRequest.get <> service.io.atomicRequest.get
      service.io.atomicResponse.get <> core.io.imageAtomicResponse.get
      core.io.imageAtomicSatp.get := service.io.atomicSatp.get
    }
    val lease = RegInit(false.B)
    when(io.kernel.fire) { lease := io.images.get.enabled }
    when(io.completion.fire) { lease := false.B }
    io.imageLease.get := lease
  }
  private val storageService = if (storageAvailable) Some(Module(new StorageVectorCuService(config))) else None
  storageService.foreach { service =>
    service.io.kernelStart := io.kernel.fire; service.io.task := io.storage.get
    service.io.kernelCompletion := io.completion.valid
    service.io.warpStart.valid := core.io.launch.fire
    service.io.warpStart.bits := core.io.launch.bits.warpId
    service.io.satp := io.vectorSatp; service.io.flush := io.vectorTlbFlush
    service.io.cancel := io.storageCancel.get
    core.io.storageEnabled.get := service.io.enabled
    val lease = RegInit(false.B)
    when(io.kernel.fire) { lease := io.storage.get.enabled }
    when(io.completion.fire) { lease := false.B }
    io.storageLease.get := lease
  }
  private val storageAtomicService =
    if (storageAtomicAvailable) Some(Module(new StorageAtomicVectorCuService(config))) else None
  storageAtomicService.foreach { service =>
    service.io.kernelStart := io.kernel.fire; service.io.task := io.storage.get
    service.io.kernelCompletion := io.completion.valid
    service.io.warpStart.valid := core.io.launch.fire; service.io.warpStart.bits := core.io.launch.bits.warpId
    service.io.satp := io.vectorSatp; service.io.flush := io.vectorTlbFlush
    service.io.cancel := io.storageCancel.get
    core.io.storageAtomicRequest.get <> service.io.atomicRequest
    service.io.atomicResponse <> core.io.storageAtomicResponse.get
    core.io.storageAtomicSatp.get := service.io.atomicSatp
  }
  private val computeUniformService =
    if (computeUniformAvailable) Some(Module(new ComputeUniformCuService(config))) else None
  computeUniformService.foreach { service =>
    service.io.kernelStart := io.kernel.fire; service.io.task := io.computeUniform.get
    service.io.kernelCompletion := io.completion.valid
    service.io.satp := io.vectorSatp; service.io.flush := io.vectorTlbFlush
    service.io.cancel := io.computeUniformCancel.get
    core.io.computeUniformEnabled.get := service.io.enabled
    val lease = RegInit(false.B)
    when(io.kernel.fire) { lease := io.computeUniform.get.enabled }
    when(io.completion.fire) { lease := false.B }
    io.computeUniformLease.get := lease
  }
  private val geometryService =
    if (geometryAvailable) Some(Module(new opengpu.graphics.GeometryScalarWorker(config, strictOwnership = true)))
    else None
  geometryService.foreach { service =>
    val enabled = RegInit(false.B)
    val task = Reg(new opengpu.graphics.GeometryInvocationLaunch)
    when(io.completion.fire) { enabled := false.B }
    val contract = Module(new GeometryKernelContract)
    contract.io.accepted := io.kernel.fire; contract.io.enabled := io.geometryEnabled.get
    contract.io.single := io.kernel.bits.gridSize.map(_ === 1.U).reduce(_ && _) &&
      io.kernel.bits.localSize.map(_ === 1.U).reduce(_ && _)
    when(io.kernel.fire) {
      enabled := io.geometryEnabled.get; task := io.geometryTask.get
    }
    core.io.geometryEnabled.get := enabled
    service.io.bind.valid := core.io.launch.fire && enabled
    service.io.bind.bits.invocation := task
    service.io.bind.bits.warpId := core.io.launch.bits.warpId
    service.io.release.valid := io.completion.fire && enabled
    service.io.release.bits := false.B
    service.io.cancel := io.geometryCancel.get
    io.geometryEvent.get <> service.io.event
    io.geometryLease.get := enabled
  }
  private val computeTextureService =
    if (computeTextureAvailable) Some(Module(new ComputeTextureCuService(config, checkedComputeTextures))) else None
  computeTextureService.foreach { service =>
    service.io.kernelStart := io.kernel.fire; service.io.task := io.computeTexture.get
    service.io.kernelCompletion := io.completion.valid
    service.io.satp := io.vectorSatp; service.io.flush := io.vectorTlbFlush
    service.io.cancel := io.computeTextureCancel.get
    core.io.computeTextureEnabled.get := service.io.enabled
    val lease = RegInit(false.B)
    when(io.kernel.fire) { lease := io.computeTexture.get.enabled }
    when(io.completion.fire) { lease := false.B }
    io.computeTextureLease.get := lease
  }
  private val counterService =
    if (atomicCounterAvailable) Some(Module(new AtomicCounterVectorCuService(config))) else None
  counterService.foreach { service =>
    service.io.kernelStart := io.kernel.fire; service.io.kernelCompletion := io.completion.valid
    service.io.task := io.atomicCounter.get; service.io.satp := io.vectorSatp; service.io.flush := io.vectorTlbFlush
    service.io.cancel := io.atomicCounterCancel.get; core.io.atomicCounterEnabled.get := service.io.enabled
    core.io.counterAtomicRequest.get <> service.io.atomicRequest;
    service.io.atomicResponse <> core.io.counterAtomicResponse.get
    core.io.counterAtomicSatp.get := service.io.atomicSatp
    val lease = RegInit(false.B)
    when(io.kernel.fire) { lease := io.atomicCounter.get.enabled }; when(io.completion.fire) { lease := false.B }
    io.atomicCounterLease.get := lease
  }
  private val system = Module(new WarpSystemControl(config))
  private val barrier = Module(new WorkgroupBarrierController(config))
  private val instructionCache = Module(
    new InstructionCache(
      config,
      instructionCacheSets,
      instructionCacheWays,
      lineBytes = 64,
      missEntries = instructionCacheMissEntries
    )
  )
  private val instructionTlb = Module(new InstructionTlb(config))
  private val instructionPageTableWalker = Module(new Sv32PageTableWalker(config))
  private val memoryInterconnect = Module(new ComputeUnitMemoryInterconnect(config))

  controller.io.kernel <> io.kernel
  if (gridSlices) { controller.io.gridSlice.get := io.gridSlice.get }
  if (evaluationPatchAvailable || tessellationInfoAvailable || fragmentInterpolationAvailable) {
    val drained = !evaluationBusy && !tessellationInfoBusy && !interpolationBusy
    io.completion.valid := controller.io.completion.valid && drained
    io.completion.bits := controller.io.completion.bits
    controller.io.completion.ready := io.completion.ready && drained
  } else io.completion <> controller.io.completion
  controller.io.activeWarps := core.io.active
  core.io.scalarInitialize <> controller.io.scalarInitialize
  core.io.vectorInitialize <> controller.io.vectorInitialize
  core.io.launch <> controller.io.launch

  system.io.in <> core.io.system
  core.io.shaderCsrWrite := system.io.vxrmWrite
  private val tessellationInfoMux =
    if (tessellationInfoAvailable) Some(Module(new TessellationScalarInfoMux(config))) else None
  private val scalarRequest = tessellationInfoMux.map(_.io.legacy).getOrElse(system.io.texSample)
  private val scalarCommit = tessellationInfoMux.map(_.io.legacyCommit).getOrElse(core.io.texCommit)
  private val scalarLegacyCommitSelected = tessellationInfoMux.map(_.io.legacyCommitSelected).getOrElse(true.B)
  tessellationInfoMux.foreach { mux =>
    mux.io.bindingActive := tessellationInfoService.get.io.active
    mux.io.stage := tessellationInfoService.get.io.stage
    mux.io.geometryOwned := geometryService.map(_.io.active).getOrElse(false.B)
    mux.io.in <> system.io.texSample
    tessellationInfoService.get.io.in <> mux.io.info
    mux.io.infoCommit <> tessellationInfoService.get.io.commit
    core.io.texCommit <> mux.io.out
  }
  if (computeUniformAvailable || geometryAvailable || computeTextureAvailable || tessellationInfoAvailable) {
    val instruction = scalarRequest.bits.decode.instruction
    val uniformSelected = computeUniformService
      .map(s => s.io.enabled && opengpu.graphics.ShaderUniformOpcode.scalar(instruction))
      .getOrElse(false.B)
    val geometrySelected = geometryService
      .map(s => s.io.active && opengpu.graphics.GeometryScalarOpcode.legal(instruction))
      .getOrElse(false.B)
    val textureSelected = computeTextureService
      .map(s =>
        s.io.enabled && (opengpu.graphics.ShaderTextureFetchOpcode
          .scalar(instruction) || opengpu.graphics.ShaderTextureSampleOpcode.scalar(instruction))
      )
      .getOrElse(false.B)
    computeUniformService.foreach { service =>
      service.io.in.valid := scalarRequest.valid && uniformSelected; service.io.in.bits := scalarRequest.bits
    }
    geometryService.foreach { service =>
      service.io.in.valid := scalarRequest.valid && geometrySelected; service.io.in.bits := scalarRequest.bits
    }
    computeTextureService.foreach { service =>
      service.io.in.valid := scalarRequest.valid && textureSelected; service.io.in.bits := scalarRequest.bits
    }
    io.texSample.valid := scalarRequest.valid && !uniformSelected && !geometrySelected && !textureSelected
    io.texSample.bits := scalarRequest.bits
    scalarRequest.ready := Mux(
      uniformSelected,
      computeUniformService.map(_.io.in.ready).getOrElse(false.B),
      Mux(
        geometrySelected,
        geometryService.map(_.io.in.ready).getOrElse(false.B),
        Mux(textureSelected, computeTextureService.map(_.io.in.ready).getOrElse(false.B), io.texSample.ready)
      )
    )
    val commits = Module(
      new RRArbiter(
        new opengpu.core.backend.writeback.ScalarCommitRequest(config),
        1 + (if (computeUniformAvailable) 1 else 0) + (if (geometryAvailable) 1
                                                       else 0) + (if (computeTextureAvailable) 1 else 0)
      )
    )
    commits.io.in(0) <> io.texWriteback
    if (computeUniformAvailable) commits.io.in(1) <> computeUniformService.get.io.commit
    if (geometryAvailable) commits.io.in(1 + (if (computeUniformAvailable) 1 else 0)) <> geometryService.get.io.commit
    if (computeTextureAvailable)
      commits.io.in(
        1 + (if (computeUniformAvailable) 1 else 0) + (if (geometryAvailable) 1 else 0)
      ) <> computeTextureService.get.io.commit
    scalarCommit <> commits.io.out
    if (computeTextureAvailable || computeUniformAvailable) {
      core.io.texFaultAddress.get := 0.U
      core.io.texPageFault.get := false.B
      if (computeUniformAvailable) when(scalarLegacyCommitSelected && commits.io.chosen === 1.U) {
        core.io.texFaultAddress.get := computeUniformService.get.io.faultAddress
        core.io.texPageFault.get := computeUniformService.get.io.pageFault
      }
      if (computeTextureAvailable)
        when(
          scalarLegacyCommitSelected && commits.io.chosen === (1 + (if (computeUniformAvailable) 1
                                                                    else 0) + (if (geometryAvailable) 1 else 0)).U
        ) {
          core.io.texFaultAddress.get := computeTextureService.get.io.faultAddress
          core.io.texPageFault.get := computeTextureService.get.io.pageFault
        }
    }
  } else {
    io.texSample <> scalarRequest
    scalarCommit <> io.texWriteback
  }
  if (
    imageAvailable || storageAvailable || computeUniformAvailable || computeTextureAvailable || atomicCounterAvailable || tessellationAvailable || evaluationPatchAvailable || fragmentInterpolationAvailable
  ) {
    val instruction = core.io.vectorTexSample.bits.issued.decode.instruction
    val imageInstruction =
      if (imageAvailable)
        opengpu.graphics.ShaderImageOpcode.legal(instruction) ||
        (if (imageAtomicAvailable) opengpu.graphics.ShaderImageOpcode.atomic(instruction) else false.B)
      else false.B
    val storageInstruction = if (storageAvailable) StorageVectorOpcode.legal(instruction) else false.B
    val storageAtomicInstruction = if (storageAtomicAvailable) StorageAtomicVectorOpcode.legal(instruction) else false.B
    val uniformInstruction =
      if (computeUniformAvailable)
        computeUniformService.get.io.enabled && opengpu.graphics.ShaderUniformOpcode.vector(instruction)
      else false.B
    val textureInstruction =
      if (computeTextureAvailable)
        computeTextureService.get.io.enabled && (opengpu.graphics.ShaderTextureFetchOpcode.vector(
          instruction
        ) || opengpu.graphics.ShaderTextureSampleOpcode.vector(instruction))
      else false.B
    val counterInstruction =
      if (atomicCounterAvailable) counterService.get.io.enabled && AtomicCounterVectorOpcode.legal(instruction)
      else false.B
    val evaluationInstruction =
      if (evaluationPatchAvailable) TessellationEvaluationPatchOpcode.legal(instruction) else false.B
    val interpolationInstruction =
      if (fragmentInterpolationAvailable) FragmentInterpolationOpcode.legal(instruction) else false.B
    interpolationService.foreach { service =>
      service.io.in.valid := core.io.vectorTexSample.valid && interpolationInstruction
      service.io.in.bits := core.io.vectorTexSample.bits
    }
    evaluationService.foreach { service =>
      service.io.in.valid := core.io.vectorTexSample.valid && evaluationInstruction
      service.io.in.bits := core.io.vectorTexSample.bits
    }
    val patchInstruction =
      if (tessellationAvailable) opengpu.graphics.tessellation.TessellationControlVectorOpcode.legal(instruction)
      else false.B
    tessellationService.foreach { service =>
      service.io.in.valid := core.io.vectorTexSample.valid && patchInstruction
      service.io.in.bits.operation := opengpu.graphics.tessellation.TessellationControlVectorOpcode
        .operation(instruction)
      service.io.in.bits.base := tessellationBases.get(core.io.vectorTexSample.bits.issued.decode.warpId)
      service.io.in.bits.vector := core.io.vectorTexSample.bits
      service.io.in.bits.sideEffectMask := core.io.imageSideEffectMask.get
    }
    image.foreach { service =>
      service.io.in.valid := core.io.vectorTexSample.valid && imageInstruction
      service.io.in.bits.issued := core.io.vectorTexSample.bits.issued
      service.io.in.bits.executionMask := core.io.vectorTexSample.bits.executionMask
      service.io.in.bits.sideEffectMask := core.io.imageSideEffectMask.get
    }
    storageService.foreach { service =>
      service.io.in.valid := core.io.vectorTexSample.valid && storageInstruction
      service.io.in.bits.issued := core.io.vectorTexSample.bits.issued
      service.io.in.bits.executionMask := core.io.vectorTexSample.bits.executionMask
      service.io.in.bits.sideEffectMask := core.io.imageSideEffectMask.get
    }
    storageAtomicService.foreach { service =>
      service.io.in.valid := core.io.vectorTexSample.valid && storageAtomicInstruction
      service.io.in.bits.issued := core.io.vectorTexSample.bits.issued
      service.io.in.bits.executionMask := core.io.vectorTexSample.bits.executionMask
      service.io.in.bits.sideEffectMask := core.io.imageSideEffectMask.get
    }
    computeUniformService.foreach { service =>
      service.io.vectorIn.valid := core.io.vectorTexSample.valid && uniformInstruction
      service.io.vectorIn.bits := core.io.vectorTexSample.bits
    }
    computeTextureService.foreach { service =>
      service.io.vectorIn.valid := core.io.vectorTexSample.valid && textureInstruction
      service.io.vectorIn.bits := core.io.vectorTexSample.bits
    }
    counterService.foreach { service =>
      service.io.in.valid := core.io.vectorTexSample.valid && counterInstruction
      service.io.in.bits.issued := core.io.vectorTexSample.bits.issued
      service.io.in.bits.executionMask := core.io.vectorTexSample.bits.executionMask
      service.io.in.bits.sideEffectMask := core.io.imageSideEffectMask.get
    }
    io.vectorTexSample.valid := core.io.vectorTexSample.valid && !imageInstruction && !storageInstruction && !storageAtomicInstruction && !uniformInstruction && !textureInstruction && !counterInstruction && !patchInstruction && !evaluationInstruction && !interpolationInstruction
    io.vectorTexSample.bits := core.io.vectorTexSample.bits
    val oldVectorReady = Mux(
      patchInstruction,
      tessellationService.map(_.io.in.ready).getOrElse(false.B),
      Mux(
        imageInstruction,
        image.map(_.io.in.ready).getOrElse(false.B),
        Mux(
          storageInstruction,
          storageService.map(_.io.in.ready).getOrElse(false.B),
          Mux(
            storageAtomicInstruction,
            storageAtomicService.map(_.io.in.ready).getOrElse(false.B),
            Mux(
              uniformInstruction,
              computeUniformService.map(_.io.vectorIn.ready).getOrElse(false.B),
              Mux(
                textureInstruction,
                computeTextureService.map(_.io.vectorIn.ready).getOrElse(false.B),
                Mux(counterInstruction, counterService.map(_.io.in.ready).getOrElse(false.B), io.vectorTexSample.ready)
              )
            )
          )
        )
      )
    )
    core.io.vectorTexSample.ready := Mux(
      interpolationInstruction,
      interpolationService.map(_.io.in.ready).getOrElse(false.B),
      Mux(evaluationInstruction, evaluationService.map(_.io.in.ready).getOrElse(false.B), oldVectorReady)
    )
    val commits = Module(
      new RRArbiter(
        new VectorCommitRequest(config),
        1 + (if (imageAvailable) 1
             else 0) + (if (storageAvailable) 1
                        else 0) + (if (computeUniformAvailable) 1
                                   else
                                     0) + (if (computeTextureAvailable) 1
                                           else
                                             0) + (if (atomicCounterAvailable) 1
                                                   else
                                                     0) + (if (storageAtomicAvailable) 1
                                                           else
                                                             0) + (if (tessellationAvailable) 1
                                                                   else
                                                                     0) + (if (evaluationPatchAvailable)
                                                                             1
                                                                           else
                                                                             0) + (if (fragmentInterpolationAvailable) 1
                                                                                   else 0)
      )
    )
    commits.io.in(0) <> io.vectorTexWriteback
    if (imageAvailable) { commits.io.in(1) <> image.get.io.commit }
    if (storageAvailable) { commits.io.in(1 + (if (imageAvailable) 1 else 0)) <> storageService.get.io.commit }
    val uniformIndex = 1 + (if (imageAvailable) 1 else 0) + (if (storageAvailable) 1 else 0)
    if (computeUniformAvailable) { commits.io.in(uniformIndex) <> computeUniformService.get.io.vectorCommit }
    val textureIndex = uniformIndex + (if (computeUniformAvailable) 1 else 0)
    if (computeTextureAvailable) { commits.io.in(textureIndex) <> computeTextureService.get.io.vectorCommit }
    val counterIndex = textureIndex + (if (computeTextureAvailable) 1 else 0)
    if (atomicCounterAvailable) { commits.io.in(counterIndex) <> counterService.get.io.commit }
    val storageAtomicIndex = counterIndex + (if (atomicCounterAvailable) 1 else 0)
    if (storageAtomicAvailable) { commits.io.in(storageAtomicIndex) <> storageAtomicService.get.io.commit }
    val patchIndex = storageAtomicIndex + (if (storageAtomicAvailable) 1 else 0)
    if (tessellationAvailable) { commits.io.in(patchIndex) <> tessellationService.get.io.commit }
    val evaluationIndex = patchIndex + (if (tessellationAvailable) 1 else 0)
    evaluationService.foreach { service =>
      // Only proven physical kernel retirement permits orphaned VRF commit
      // discard. Accepted patch traffic itself must still drain first.
      commits.io.in(evaluationIndex).valid := service.io.commit.valid && !graphicsKernelRetired
      commits.io.in(evaluationIndex).bits := service.io.commit.bits
      service.io.commit.ready := graphicsKernelRetired || commits.io.in(evaluationIndex).ready
    }
    val interpolationIndex = evaluationIndex + (if (evaluationPatchAvailable) 1 else 0)
    interpolationService.foreach { service =>
      commits.io.in(interpolationIndex).valid := service.io.commit.valid && !graphicsKernelRetired
      commits.io.in(interpolationIndex).bits := service.io.commit.bits
      service.io.commit.ready := graphicsKernelRetired || commits.io.in(interpolationIndex).ready
    }
    core.io.vectorTexCommit <> commits.io.out
    core.io.imageFault.get.valid := false.B
    core.io.imageFault.get.bits := 0.U.asTypeOf(core.io.imageFault.get.bits)
    interpolationService.foreach { service =>
      when(commits.io.chosen === interpolationIndex.U) {
        val failed = service.io.status =/= FragmentInterpolationQueryStatus.ok.U
        val commit = service.io.commit.bits
        core.io.imageFault.get.valid := service.io.commit.valid && failed && commits.io.out.valid
        core.io.imageFault.get.bits.warpId := commit.writeback.warpId
        core.io.imageFault.get.bits.pc := commit.pc
        core.io.imageFault.get.bits.warpActiveMask := commit.warpActiveMask
        core.io.imageFault.get.bits.faultMask := commit.warpActiveMask
        core.io.imageFault.get.bits.vd := commit.writeback.vd
        core.io.imageFault.get.bits.writeVd := true.B
      }
    }
    evaluationService.foreach { service =>
      when(commits.io.chosen === evaluationIndex.U) {
        core.io.imageFault.get.valid := service.io.commit.valid && service.io.status =/= 0.U && commits.io.out.valid
        core.io.imageFault.get.bits.warpId := service.io.commit.bits.writeback.warpId
        core.io.imageFault.get.bits.pc := service.io.commit.bits.pc
        core.io.imageFault.get.bits.warpActiveMask := service.io.commit.bits.warpActiveMask
        core.io.imageFault.get.bits.faultMask := service.io.commit.bits.warpActiveMask
        core.io.imageFault.get.bits.vd := service.io.commit.bits.writeback.vd
        core.io.imageFault.get.bits.writeVd := true.B
      }
    }
    if (tessellationAvailable) {
      val service = tessellationService.get
      val heldInstruction = RegEnable(service.io.in.bits.vector.issued.decode.instruction, service.io.in.fire)
      when(commits.io.chosen === patchIndex.U) {
        core.io.imageFault.get.valid := service.io.commit.valid && service.io.status =/= 0.U && commits.io.out.valid
        core.io.imageFault.get.bits.warpId := service.io.commit.bits.writeback.warpId
        core.io.imageFault.get.bits.pc := service.io.commit.bits.pc
        core.io.imageFault.get.bits.warpActiveMask := service.io.commit.bits.warpActiveMask
        core.io.imageFault.get.bits.faultMask := service.io.commit.bits.warpActiveMask
        core.io.imageFault.get.bits.vd := service.io.commit.bits.writeback.vd
        core.io.imageFault.get.bits.writeVd := opengpu.graphics.tessellation.TessellationControlVectorOpcode
          .load(heldInstruction)
        core.io.imageFault.get.bits.isStore := opengpu.graphics.tessellation.TessellationControlVectorOpcode
          .store(heldInstruction)
      }
    }
    if (imageAvailable) {
      when(commits.io.chosen === 1.U) {
        core.io.imageFault.get.valid := image.get.io.fault.valid && commits.io.out.valid
        core.io.imageFault.get.bits := image.get.io.fault.bits
      }
    }
    if (storageAvailable) {
      when(commits.io.chosen === (1 + (if (imageAvailable) 1 else 0)).U) {
        core.io.imageFault.get.valid := storageService.get.io.fault.valid && commits.io.out.valid
        core.io.imageFault.get.bits := storageService.get.io.fault.bits
      }
    }
    if (computeUniformAvailable) {
      when(commits.io.chosen === uniformIndex.U) {
        val service = computeUniformService.get
        core.io.imageFault.get.valid := service.io.vectorCommit.valid && service.io.status =/= 0.U && commits.io.out.valid
        core.io.imageFault.get.bits := 0.U.asTypeOf(core.io.imageFault.get.bits)
        core.io.imageFault.get.bits.warpId := service.io.vectorCommit.bits.writeback.warpId
        core.io.imageFault.get.bits.pc := service.io.vectorCommit.bits.pc
        core.io.imageFault.get.bits.warpActiveMask := service.io.vectorCommit.bits.warpActiveMask
        core.io.imageFault.get.bits.faultMask := service.io.faultMask
        core.io.imageFault.get.bits.pageFault := service.io.pageFault
        core.io.imageFault.get.bits.vd := service.io.vectorCommit.bits.writeback.vd
        core.io.imageFault.get.bits.writeVd := true.B
        core.io.imageFault.get.bits.addresses := VecInit(Seq.fill(config.lanes)(service.io.faultAddress))
      }
    }
    if (computeTextureAvailable) {
      when(commits.io.chosen === textureIndex.U) {
        val service = computeTextureService.get
        core.io.imageFault.get.valid := service.io.vectorCommit.valid && service.io.responseFault && commits.io.out.valid
        core.io.imageFault.get.bits := 0.U.asTypeOf(core.io.imageFault.get.bits)
        core.io.imageFault.get.bits.warpId := service.io.vectorCommit.bits.writeback.warpId
        core.io.imageFault.get.bits.pc := service.io.vectorCommit.bits.pc
        core.io.imageFault.get.bits.warpActiveMask := service.io.vectorCommit.bits.warpActiveMask
        core.io.imageFault.get.bits.faultMask := service.io.vectorCommit.bits.warpActiveMask
        core.io.imageFault.get.bits.pageFault := service.io.pageFault
        core.io.imageFault.get.bits.vd := service.io.vectorCommit.bits.writeback.vd
        core.io.imageFault.get.bits.writeVd := service.io.vectorFaultWritesVd
        core.io.imageFault.get.bits.addresses := VecInit(Seq.fill(config.lanes)(service.io.faultAddress))
      }
    }
    if (storageAtomicAvailable) {
      when(commits.io.chosen === storageAtomicIndex.U) {
        core.io.imageFault.get.valid := storageAtomicService.get.io.fault.valid && commits.io.out.valid
        core.io.imageFault.get.bits := storageAtomicService.get.io.fault.bits
      }
    }
    if (atomicCounterAvailable) {
      when(commits.io.chosen === counterIndex.U) {
        core.io.imageFault.get.valid := counterService.get.io.fault.valid && commits.io.out.valid
        core.io.imageFault.get.bits := counterService.get.io.fault.bits
      }
    }
  } else {
    io.vectorTexSample <> core.io.vectorTexSample
    core.io.vectorTexCommit <> io.vectorTexWriteback
  }
  core.io.restore <> system.io.restore
  system.io.restoreEmpty := core.io.restoreEmpty
  private val patchBarrier =
    if (tessellationAvailable) Some(Module(new opengpu.graphics.tessellation.TessellationCuBarrier(config))) else None
  barrier.io.arrive.valid := system.io.barrier.valid && !tessellationEnabled.getOrElse(false.B)
  barrier.io.arrive.bits := system.io.barrier.bits
  system.io.barrier.ready := Mux(
    tessellationEnabled.getOrElse(false.B),
    patchBarrier.map(_.io.in.ready).getOrElse(false.B),
    barrier.io.arrive.ready
  )
  patchBarrier.foreach { b =>
    b.io.in.valid := system.io.barrier.valid && tessellationEnabled.get; b.io.in.bits := system.io.barrier.bits
    b.io.bases := tessellationBases.get; b.io.kernelStart := io.kernel.fire; b.io.cancel := io.tessellationCancel.get
    b.io.memoryIdle := core.io.sharedMemoryIdle
    b.io.terminal := io.tessellationTerminal.get; io.tessellationPark.get <> b.io.park;
    b.io.resume <> io.tessellationResume.get
  }
  barrier.io.residentWarps := controller.io.residentWarps
  barrier.io.dispatchComplete := controller.io.workgroupDispatchComplete
  barrier.io.memoryIdle := core.io.sharedMemoryIdle
  private val resumeArbiter = Module(new RRArbiter(new SimtPath(config), 2 + (if (tessellationAvailable) 1 else 0)))
  resumeArbiter.io.in(0) <> system.io.resume
  resumeArbiter.io.in(1) <> barrier.io.release
  if (tessellationAvailable) { resumeArbiter.io.in(2) <> patchBarrier.get.io.out }
  core.io.faultResume <> resumeArbiter.io.out
  private val rawWarpFinish = Wire(Valid(UInt(config.warpIdWidth.W)))
  rawWarpFinish := system.io.finish
  private val warpFinish = Wire(Valid(UInt(config.warpIdWidth.W)))
  warpFinish := rawWarpFinish
  private val patchFinish =
    if (tessellationAvailable) Some(Module(new opengpu.graphics.tessellation.TessellationCuFinish(config))) else None
  patchFinish.foreach { f =>
    f.io.kernelStart := io.kernel.fire; f.io.terminal := io.tessellationTerminal.get
    f.io.launch.valid := core.io.launch.fire && tessellationEnabled.get
    f.io.launch.bits.warp := core.io.launch.bits.warpId; f.io.launch.bits.mask := core.io.launch.bits.activeMask
    f.io.launch.bits.base := tessellationBases.get(core.io.launch.bits.warpId)
    f.io.in.valid := rawWarpFinish.valid && tessellationEnabled.get
    f.io.in.bits.warp := rawWarpFinish.bits
    f.io.in.bits.normal := system.io.finish.valid && system.io.finish.bits === rawWarpFinish.bits
    io.tessellationFinish.get <> f.io.finish
    when(tessellationEnabled.get) { warpFinish := f.io.retired }
  }
  if (tessellationAvailable) { tessellationControlBusy := patchBarrier.get.io.busy || patchFinish.get.io.busy }
  core.io.finish := warpFinish; controller.io.finish := warpFinish
  interpolationService.foreach(_.io.warpEnd := warpFinish)

  private val fetchRequest = Wire(Decoupled(new InstructionFetchRequest(config)))
  private val fetchResponse = Wire(Decoupled(new InstructionFetchResponse(config)))
  if (executionLimits) {
    val guard = Module(new opengpu.core.frontend.WarpInstructionGuard(config))
    val kernelLimit = RegEnable(io.execution.get.instructionLimit, 0.U, io.kernel.fire)
    guard.io.request <> core.io.fetchRequest; core.io.fetchResponse <> guard.io.response
    fetchRequest <> guard.io.physicalRequest; guard.io.physicalResponse <> fetchResponse
    guard.io.launch.valid := core.io.launch.fire; guard.io.launch.bits.warpId := core.io.launch.bits.warpId
    guard.io.launch.bits.instructions := kernelLimit; guard.io.finish := warpFinish
    guard.io.kernelStart := io.kernel.fire; guard.io.interrupt := io.execution.get.interrupt
  } else { fetchRequest <> core.io.fetchRequest; core.io.fetchResponse <> fetchResponse }

  private val instructionTranslationEnabled = io.instructionSatp(31)
  instructionTlb.io.in.valid :=
    fetchRequest.valid && instructionTranslationEnabled
  instructionTlb.io.in.bits := fetchRequest.bits
  fetchRequest.ready := Mux(
    instructionTranslationEnabled,
    instructionTlb.io.in.ready,
    instructionCache.io.fetch.ready
  )
  instructionCache.io.fetch.valid := Mux(
    instructionTranslationEnabled,
    instructionTlb.io.physicalRequest.valid,
    fetchRequest.valid
  )
  instructionCache.io.fetch.bits := Mux(
    instructionTranslationEnabled,
    instructionTlb.io.physicalRequest.bits,
    fetchRequest.bits
  )
  instructionTlb.io.physicalRequest.ready :=
    instructionTranslationEnabled && instructionCache.io.fetch.ready
  instructionTlb.io.physicalResponse.valid :=
    instructionTranslationEnabled && instructionCache.io.response.valid
  instructionTlb.io.physicalResponse.bits := instructionCache.io.response.bits
  instructionCache.io.response.ready := Mux(
    instructionTranslationEnabled,
    instructionTlb.io.physicalResponse.ready,
    fetchResponse.ready
  )
  fetchResponse.valid := Mux(
    instructionTranslationEnabled,
    instructionTlb.io.out.valid,
    instructionCache.io.response.valid
  )
  fetchResponse.bits := Mux(
    instructionTranslationEnabled,
    instructionTlb.io.out.bits,
    instructionCache.io.response.bits
  )
  instructionTlb.io.out.ready :=
    instructionTranslationEnabled && fetchResponse.ready
  memoryInterconnect.io.instructionRequest <> instructionCache.io.lowerRequest
  instructionCache.io.lowerResponse <> memoryInterconnect.io.instructionResponse
  instructionCache.io.invalidate := io.invalidateInstructionCache
  instructionTlb.io.translationEnabled := instructionTranslationEnabled
  instructionTlb.io.asid := io.instructionSatp(30, 22)
  instructionTlb.io.flush := io.instructionTlbFlush
  instructionPageTableWalker.io.rootPpn := io.instructionSatp(19, 0)
  instructionPageTableWalker.io.request <> instructionTlb.io.pageWalkRequest
  instructionTlb.io.pageWalkResponse <> instructionPageTableWalker.io.response
  memoryInterconnect.io.instructionPageTableRequest <>
    instructionPageTableWalker.io.memoryRequest
  instructionPageTableWalker.io.memoryResponse <>
    memoryInterconnect.io.instructionPageTableResponse
  memoryInterconnect.io.dataRequest <> core.io.vectorMemoryRequest
  core.io.vectorMemoryResponse <> memoryInterconnect.io.dataResponse
  core.io.vectorSatp := io.vectorSatp
  core.io.vectorTlbFlush := io.vectorTlbFlush
  memoryInterconnect.io.dataPageTableRequest <> core.io.vectorPageTableRequest
  core.io.vectorPageTableResponse <> memoryInterconnect.io.dataPageTableResponse
  if (storageAvailable || computeUniformAvailable || computeTextureAvailable || atomicCounterAvailable) {
    val baseRequest = Wire(Decoupled(new ComputeMemoryRequest(config, 64, 8)))
    val baseResponse = Wire(Flipped(Decoupled(new ComputeMemoryResponse(64, 8))))
    if (imageAvailable) {
      val service = image.get
      service.io.coreRequest <> memoryInterconnect.io.memoryRequest
      memoryInterconnect.io.memoryResponse <> service.io.coreResponse
      baseRequest <> service.io.memoryRequest
      service.io.memoryResponse <> baseResponse
    } else {
      baseRequest <> memoryInterconnect.io.memoryRequest
      memoryInterconnect.io.memoryResponse <> baseResponse
    }
    val storagePortAvailable = storageAvailable || atomicCounterAvailable
    val sharedStorage = if (atomicCounterAvailable) Some(Module(new SharedStorageCounterPort(config))) else None
    sharedStorage.foreach { shared =>
      if (storageAvailable) {
        shared.io.storageRequest <> storageService.get.io.memoryRequest
        storageService.get.io.memoryResponse <> shared.io.storageResponse
      } else {
        shared.io.storageRequest.valid := false.B
        shared.io.storageRequest.bits := 0.U.asTypeOf(shared.io.storageRequest.bits)
        shared.io.storageResponse.ready := true.B
      }
      shared.io.counterRequest <> counterService.get.io.memoryRequest
      counterService.get.io.memoryResponse <> shared.io.counterResponse
    }
    val sharedStorageAtomic = if (storageAtomicAvailable) Some(Module(new SharedStorageCounterPort(config))) else None
    sharedStorageAtomic.foreach { shared =>
      if (atomicCounterAvailable) {
        shared.io.storageRequest <> sharedStorage.get.io.request
        sharedStorage.get.io.response <> shared.io.storageResponse
      } else {
        shared.io.storageRequest <> storageService.get.io.memoryRequest
        storageService.get.io.memoryResponse <> shared.io.storageResponse
      }
      shared.io.counterRequest <> storageAtomicService.get.io.memoryRequest
      storageAtomicService.get.io.memoryResponse <> shared.io.counterResponse
    }
    val arbiter = Module(
      new RRArbiter(
        new ComputeMemoryRequest(config, 64, 16),
        1 + (if (storagePortAvailable) 1 else 0) + (if (computeUniformAvailable) 1
                                                    else 0) + (if (computeTextureAvailable) 1 else 0)
      )
    )
    val offers = Module(new Queue(new ComputeMemoryRequest(config, 64, 16), 2, pipe = true))
    arbiter.io.in(0).valid := baseRequest.valid; arbiter.io.in(0).bits := baseRequest.bits
    baseRequest.ready := arbiter.io.in(0).ready
    if (storagePortAvailable) {
      val source =
        if (storageAtomicAvailable) sharedStorageAtomic.get.io.request
        else if (atomicCounterAvailable) sharedStorage.get.io.request
        else storageService.get.io.memoryRequest
      arbiter.io.in(1).valid := source.valid
      arbiter.io.in(1).bits := source.bits
      arbiter.io.in(1).bits.transactionId := source.bits.transactionId.pad(4) + 8.U
      source.ready := arbiter.io.in(1).ready
    }
    if (computeUniformAvailable) {
      val port = arbiter.io.in(1 + (if (storagePortAvailable) 1 else 0))
      port.valid := computeUniformService.get.io.memoryRequest.valid
      port.bits := computeUniformService.get.io.memoryRequest.bits
      port.bits.transactionId := computeUniformService.get.io.memoryRequest.bits.transactionId.pad(4) + 11.U
      computeUniformService.get.io.memoryRequest.ready := port.ready
    }
    if (computeTextureAvailable) {
      val port = arbiter.io.in(1 + (if (storagePortAvailable) 1 else 0) + (if (computeUniformAvailable) 1 else 0))
      port.valid := computeTextureService.get.io.memoryRequest.valid
      port.bits := computeTextureService.get.io.memoryRequest.bits
      port.bits.transactionId := computeTextureService.get.io.memoryRequest.bits.transactionId.pad(4) + 13.U
      computeTextureService.get.io.memoryRequest.ready := port.ready
    }
    offers.io.enq <> arbiter.io.out; io.memoryRequest <> offers.io.deq
    val id = io.memoryResponse.bits.transactionId
    val baseReply = id < (if (imageAvailable) 8 else 4).U
    val storageReply = if (storagePortAvailable) id >= 8.U && id <= 10.U else false.B
    val uniformReply = if (computeUniformAvailable) id >= 11.U && id <= 12.U else false.B
    val textureReply = if (computeTextureAvailable) id >= 13.U else false.B
    baseResponse.valid := io.memoryResponse.valid && baseReply; baseResponse.bits := io.memoryResponse.bits
    if (storageAtomicAvailable) {
      sharedStorageAtomic.get.io.response.valid := io.memoryResponse.valid && storageReply
      sharedStorageAtomic.get.io.response.bits := io.memoryResponse.bits
      sharedStorageAtomic.get.io.response.bits.transactionId := id - 8.U
    } else if (atomicCounterAvailable) {
      sharedStorage.get.io.response.valid := io.memoryResponse.valid && storageReply
      sharedStorage.get.io.response.bits := io.memoryResponse.bits
      sharedStorage.get.io.response.bits.transactionId := id - 8.U
    } else {
      storageService.foreach { service =>
        service.io.memoryResponse.valid := io.memoryResponse.valid && storageReply
        service.io.memoryResponse.bits := io.memoryResponse.bits
        service.io.memoryResponse.bits.transactionId := id - 8.U
      }
    }
    computeUniformService.foreach { service =>
      service.io.memoryResponse.valid := io.memoryResponse.valid && uniformReply
      service.io.memoryResponse.bits := io.memoryResponse.bits
      service.io.memoryResponse.bits.transactionId := id - 11.U
    }
    computeTextureService.foreach { service =>
      service.io.memoryResponse.valid := io.memoryResponse.valid && textureReply
      service.io.memoryResponse.bits := io.memoryResponse.bits
      service.io.memoryResponse.bits.transactionId := id - 13.U
    }
    io.memoryResponse.ready := (baseReply && baseResponse.ready) ||
      (storageReply && (if (storageAtomicAvailable) sharedStorageAtomic.get.io.response.ready
                        else if (atomicCounterAvailable) sharedStorage.get.io.response.ready
                        else storageService.map(_.io.memoryResponse.ready).getOrElse(false.B))) ||
      (uniformReply && computeUniformService.map(_.io.memoryResponse.ready).getOrElse(false.B)) ||
      (textureReply && computeTextureService.map(_.io.memoryResponse.ready).getOrElse(false.B))
    val namespaceGuard = Module(
      new StorageResponseNamespaceGuard(
        imageAvailable,
        computeUniformAvailable,
        storagePortAvailable,
        computeTextureAvailable
      )
    )
    namespaceGuard.io.valid := io.memoryResponse.valid
    namespaceGuard.io.id := io.memoryResponse.bits.transactionId
  } else if (imageAvailable) {
    val service = image.get
    service.io.coreRequest <> memoryInterconnect.io.memoryRequest
    memoryInterconnect.io.memoryResponse <> service.io.coreResponse
    io.memoryRequest <> service.io.memoryRequest
    service.io.memoryResponse <> io.memoryResponse
  } else {
    io.memoryRequest <> memoryInterconnect.io.memoryRequest
    memoryInterconnect.io.memoryResponse <> io.memoryResponse
  }
  core.io.l1Invalidate <> io.l1Invalidate
  io.l1InvalidateDone <> core.io.l1InvalidateDone
  io.globalAtomicRequest <> core.io.globalAtomicRequest
  core.io.globalAtomicResponse <> io.globalAtomicResponse

  io.fpu <> core.io.fpu
  core.io.fpuInitialize.valid := false.B
  core.io.fpuInitialize.bits := 0.U.asTypeOf(core.io.fpuInitialize.bits)
  io.vector <> core.io.vector
  io.memory <> core.io.memory
  // CSR, ECALL and EBREAK are decoded system instructions, but this GPU does
  // not implement a privileged/CSR execution service.  Report them through
  // the architectural trap path instead of leaving the warp permanently
  // backpressured at an unserviced extension port.
  private val trapArbiter = Module(new RRArbiter(new CoreTrapEvent(config), 2 + (if (tessellationAvailable) 1 else 0)))
  trapArbiter.io.in(0) <> core.io.trap
  trapArbiter.io.in(1).valid := system.io.unsupported.valid
  trapArbiter.io.in(1).bits.warpId :=
    system.io.unsupported.bits.decode.warpId
  trapArbiter.io.in(1).bits.pc := system.io.unsupported.bits.decode.pc
  trapArbiter.io.in(1).bits.activeMask :=
    system.io.unsupported.bits.decode.activeMask
  trapArbiter.io.in(1).bits.cause :=
    Mux(
      system.io.unsupported.bits.decode.decoded.join,
      opengpu.core.trap.TrapCause.simtStackUnderflow.U,
      opengpu.core.trap.TrapCause.illegalInstruction.U
    )
  trapArbiter.io.in(1).bits.tval :=
    Mux(
      system.io.unsupported.bits.decode.decoded.join,
      system.io.unsupported.bits.decode.pc,
      system.io.unsupported.bits.decode.instruction
    )
  trapArbiter.io.in(1).bits.laneFaultMask :=
    system.io.unsupported.bits.decode.activeMask
  system.io.unsupported.ready := trapArbiter.io.in(1).ready
  if (tessellationAvailable) { trapArbiter.io.in(2) <> patchBarrier.get.io.trap }
  tessellationInfoTrap := trapArbiter.io.out.valid
  if (finishOnTrap) {
    // Retire the complete arbiter, including unsupported system instructions.
    // Public trap stalls and simultaneous peer cease retain distinct owners.
    val retirement = Module(new opengpu.core.trap.ShaderTrapRetirement(config))
    retirement.io.in <> trapArbiter.io.out; io.trap <> retirement.io.out
    retirement.io.normalFinish := system.io.finish; retirement.io.kernelStart := io.kernel.fire
    rawWarpFinish := retirement.io.finish
    io.completion.bits.success := controller.io.completion.bits.success && !retirement.io.failed
  } else { io.trap <> trapArbiter.io.out }
  core.io.simtBranch <> io.simtBranch

  io.committedWriteback := core.io.committedWriteback
  io.committedVectorWriteback := core.io.committedVectorWriteback
  io.committedFpuWriteback := core.io.committedFpuWriteback
  io.committedFpuFlags := core.io.committedFpuFlags
  io.committedFpuIntegerWriteback := core.io.committedFpuIntegerWriteback
  io.active := core.io.active
  io.blocked := core.io.blocked
  io.barrierWaiting := barrier.io.waiting | patchBarrier.map(_.io.waiting).getOrElse(0.U)
}
