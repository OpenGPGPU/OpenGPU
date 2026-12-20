package opengpu.system

import chisel3._
import chisel3.util._
import opengpu.config.GpuConfig
import opengpu.core.memory.ShaderPayloadBinding
import opengpu.graphics.{ShaderImageTask, ShaderPayloadConfig, ShaderPayloadPin, SharedShaderTaskRouter}

/** Adapts the existing native renderer and the tessellation job owner to the same tagged CU pool. The legacy renderer
  * cannot issue patch or geometry operations; the tessellation owner's sidebands remain task-owned.
  */
class TessellationHostShaderRouter(
    config: GpuConfig,
    numComputeUnits: Int,
    taskIdWidth: Int,
    tasksPerClient: Int,
    payload: Option[ShaderPayloadConfig] = None,
    imageAvailable: Boolean = false,
    legacyGeometry: Boolean = false,
    tessellationImageAvailable: Boolean = false,
    evaluationPatchAvailable: Boolean = false,
    tessellationInfoAvailable: Boolean = false,
    fragmentInterpolationAvailable: Boolean = false,
    tessellationFragmentInterpolationAvailable: Boolean = false,
    fragmentBuffersAvailable: Boolean = false
) extends Module {
  def this(
      config: GpuConfig,
      numComputeUnits: Int,
      taskIdWidth: Int,
      tasksPerClient: Int,
      payload: Option[ShaderPayloadConfig],
      imageAvailable: Boolean,
      legacyGeometry: Boolean,
      tessellationImageAvailable: Boolean,
      evaluationPatchAvailable: Boolean,
      tessellationInfoAvailable: Boolean,
      fragmentInterpolationAvailable: Boolean,
      tessellationFragmentInterpolationAvailable: Boolean
  ) = this(
    config,
    numComputeUnits,
    taskIdWidth,
    tasksPerClient,
    payload,
    imageAvailable,
    legacyGeometry,
    tessellationImageAvailable,
    evaluationPatchAvailable,
    tessellationInfoAvailable,
    fragmentInterpolationAvailable,
    tessellationFragmentInterpolationAvailable,
    false
  )

  // Preserve the previous full JVM constructor with the language service disabled.
  def this(
      config: GpuConfig,
      numComputeUnits: Int,
      taskIdWidth: Int,
      tasksPerClient: Int,
      payload: Option[ShaderPayloadConfig],
      imageAvailable: Boolean,
      legacyGeometry: Boolean,
      tessellationImageAvailable: Boolean,
      evaluationPatchAvailable: Boolean
  ) =
    this(
      config,
      numComputeUnits,
      taskIdWidth,
      tasksPerClient,
      payload,
      imageAvailable,
      legacyGeometry,
      tessellationImageAvailable,
      evaluationPatchAvailable,
      false
    )

  require(!tessellationImageAvailable || imageAvailable, "tessellation images require the shared image path")
  require(!tessellationFragmentInterpolationAvailable || fragmentInterpolationAvailable)
  require(numComputeUnits > 0 && taskIdWidth > 0 && tasksPerClient > 0)
  private val pins = 2 * tasksPerClient + 2
  val io = IO(new Bundle {
    val legacy = new SharedCuGraphicsPort(
      config,
      taskIdWidth,
      numComputeUnits,
      geometryAvailable = legacyGeometry,
      imageAvailable = imageAvailable,
      fragmentBuffersAvailable = fragmentBuffersAvailable,
      fragmentInterpolationAvailable = fragmentInterpolationAvailable
    )
    val tessellation = new SharedCuGraphicsPort(
      config,
      taskIdWidth,
      numComputeUnits,
      geometryAvailable = true,
      tessellationAvailable = true,
      imageAvailable = tessellationImageAvailable,
      evaluationPatchAvailable = evaluationPatchAvailable,
      tessellationInfoAvailable = tessellationInfoAvailable,
      fragmentInterpolationAvailable = tessellationFragmentInterpolationAvailable
    )
    val pool = Flipped(
      new SharedCuGraphicsPort(
        config,
        taskIdWidth,
        numComputeUnits,
        geometryAvailable = true,
        tessellationAvailable = true,
        imageAvailable = imageAvailable,
        fragmentBuffersAvailable = fragmentBuffersAvailable,
        evaluationPatchAvailable = evaluationPatchAvailable,
        tessellationInfoAvailable = tessellationInfoAvailable,
        fragmentInterpolationAvailable = fragmentInterpolationAvailable
      )
    )
    val clientPayload = payload.map(p => Input(Vec(2, Valid(new ShaderPayloadBinding(config, p)))))
    val poolPayload = payload.map(p => Output(Valid(new ShaderPayloadBinding(config, p))))
    val payloadPins = payload.map(p => Output(Vec(pins, Valid(new ShaderPayloadPin(p)))))
    val drained = Output(Bool())
  })
  private val router = Module(
    new SharedShaderTaskRouter(
      config,
      numComputeUnits,
      2,
      taskIdWidth,
      tasksPerClient,
      payload,
      geometryAvailable = true,
      tessellationAvailable = true,
      imageAvailable = imageAvailable,
      fragmentBuffersAvailable = fragmentBuffersAvailable,
      evaluationPatchAvailable = evaluationPatchAvailable,
      tessellationInfoAvailable = tessellationInfoAvailable,
      fragmentInterpolationAvailable = fragmentInterpolationAvailable
    )
  )
  private val legacy = router.io.clients(0)
  legacy.launch <> io.legacy.launch
  io.legacy.completion <> legacy.completion
  io.legacy.trap <> legacy.trap
  io.legacy.texture <> legacy.texture
  io.legacy.owned := legacy.owned; io.legacy.taskIds := legacy.taskIds
  legacy.invalidate <> io.legacy.invalidate; io.legacy.invalidateDone <> legacy.invalidateDone
  legacy.nativeResources := io.legacy.nativeResources; legacy.uniformResources := io.legacy.uniformResources
  if (imageAvailable) legacy.imageTask.get := io.legacy.imageTask.get
  legacy.fragmentBuffers.foreach(_ := io.legacy.fragmentBuffers.get)
  if (fragmentInterpolationAvailable) {
    legacy.fragmentInterpolationVersion.get := io.legacy.fragmentInterpolationVersion.get
    io.legacy.fragmentInterpolation.get <> legacy.fragmentInterpolation.get
  }
  if (legacyGeometry) {
    legacy.geometryTask.get := io.legacy.geometryTask.get
    io.legacy.geometryEvent.get <> legacy.geometryEvent.get
    legacy.geometryCancel.get := io.legacy.geometryCancel.get
  } else {
    legacy.geometryTask.get.valid := false.B; legacy.geometryTask.get.bits := 0.U.asTypeOf(legacy.geometryTask.get.bits)
  }
  if (evaluationPatchAvailable) {
    legacy.evaluationPatchBinding.get := 0.U.asTypeOf(legacy.evaluationPatchBinding.get)
    for (cu <- 0 until numComputeUnits) {
      val p = legacy.evaluationPatch.get(cu)
      p.request.ready := false.B; p.result.valid := false.B; p.result.bits := 0.U.asTypeOf(p.result.bits);
      p.cancel := false.B
      assert(!p.request.valid, "legacy renderer cannot issue TES patch reads")
    }
  }
  legacy.tessellationBases.get.valid := false.B;
  legacy.tessellationBases.get.bits := 0.U.asTypeOf(legacy.tessellationBases.get.bits)
  for (cu <- 0 until numComputeUnits) {
    if (!legacyGeometry) { legacy.geometryEvent.get(cu).ready := false.B; legacy.geometryCancel.get(cu) := false.B }
    val patch = legacy.tessellation.get(cu)
    patch.request.ready := false.B; patch.park.ready := false.B; patch.finish.ready := false.B
    patch.result.valid := false.B; patch.result.bits := 0.U.asTypeOf(patch.result.bits)
    patch.resume.valid := false.B; patch.resume.bits := 0.U.asTypeOf(patch.resume.bits)
    patch.cancel := false.B; patch.terminal := false.B
    when(
      (if (legacyGeometry) false.B
       else legacy.geometryEvent.get(cu).valid) || patch.request.valid || patch.park.valid || patch.finish.valid
    ) {
      assert(false.B, "legacy graphics task emitted tessellation or geometry traffic")
    }
  }
  private val tessellation = router.io.clients(1)
  if (tessellationFragmentInterpolationAvailable) {
    tessellation.fragmentInterpolationVersion.get := io.tessellation.fragmentInterpolationVersion.get
    io.tessellation.fragmentInterpolation.get <> tessellation.fragmentInterpolation.get
  } else if (fragmentInterpolationAvailable) SharedCuGraphicsPort.disableFragmentInterpolation(tessellation)
  // This owner has no GIR2 reader. Do not grant buffers to its patch or fragment programs.
  tessellation.fragmentBuffers.foreach(b => b := 0.U.asTypeOf(b))
  tessellation.launch <> io.tessellation.launch
  io.tessellation.completion <> tessellation.completion
  io.tessellation.trap <> tessellation.trap
  io.tessellation.texture <> tessellation.texture
  io.tessellation.owned := tessellation.owned; io.tessellation.taskIds := tessellation.taskIds
  tessellation.invalidate <> io.tessellation.invalidate; io.tessellation.invalidateDone <> tessellation.invalidateDone
  tessellation.nativeResources := io.tessellation.nativeResources
  tessellation.uniformResources := io.tessellation.uniformResources
  tessellation.geometryTask.get := io.tessellation.geometryTask.get
  io.tessellation.geometryEvent.get <> tessellation.geometryEvent.get
  tessellation.geometryCancel.get := io.tessellation.geometryCancel.get
  if (evaluationPatchAvailable) {
    tessellation.evaluationPatchBinding.get := io.tessellation.evaluationPatchBinding.get
    io.tessellation.evaluationPatch.get <> tessellation.evaluationPatch.get
  }
  tessellation.tessellationBases.get := io.tessellation.tessellationBases.get
  io.tessellation.tessellation.get <> tessellation.tessellation.get
  // A launch snapshots its own publication, independently of the legacy owner.
  // Frozen factories retain the explicit disabled publication.
  if (imageAvailable)
    tessellation.imageTask.get := (if (tessellationImageAvailable)
                                     io.tessellation.imageTask.get
                                   else 0.U.asTypeOf(new ShaderImageTask))
  io.pool <> router.io.pool
  if (payload.nonEmpty) {
    router.io.clientPayload.get := io.clientPayload.get
    io.poolPayload.get := router.io.poolPayload.get
    io.payloadPins.get := router.io.payloadPins.get
  }
  io.drained := router.io.drained

  if (tessellationInfoAvailable) {
    legacy.tessellationTask.get := 0.U.asTypeOf(legacy.tessellationTask.get)
    legacy.tessellationInfoCancel.get := VecInit(Seq.fill(numComputeUnits)(false.B))
  }
  if (tessellationInfoAvailable) {
    tessellation.tessellationTask.get := io.tessellation.tessellationTask.get
    tessellation.tessellationInfoCancel.get := io.tessellation.tessellationInfoCancel.get
  }
}
