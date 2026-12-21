package opengpu.system

/** Resource composition for the next complete two-CU owner product.
  *
  * computeStage is an explicitly intermediate factory. It retains every protected native, query, feedback, tessellation
  * and compute service of v1, adding the checked per-active-lane shared atomic owner on both CUs. It does not qualify
  * the final v2 geometry/layered contract or advertise a GLES API. NativeOwnerHostProfile remains the frozen, distinct
  * 96-word v1 factory.
  */
object OwnerResourceProfile {
  val version = 2
  val id = "two-cu-vga60-owner-v2"
  val computeStageId = id + "-compute-stage"
  val targetFps = 60

  /** Preserve the caller's native configuration and all discovery records. A future layered/geometry configuration
    * composes with this function; there is deliberately no fixed discovery-word count in this contract.
    */
  def withComputeAtomics(base: NativeAlignmentHostConfig): NativeAlignmentHostConfig = {
    require(base.computeUnits == 2 && base.execution.lanes == 16 && base.execution.warps == 8)
    require(base.execution.sharedMemoryBytes == 16384 && base.execution.sharedMemoryBanks == 16)
    require(base.execution.enableVector && base.execution.enableFpu && base.nativeProtectedSources)
    val enabled = base.copy(execution = base.execution.copy(enableSharedVectorAtomics = true))
    require(
      enabled.requiredDiscovery.toMap.apply(ComputeResourceCapabilities.base + 8) ==
        (base.requiredDiscovery.toMap.apply(ComputeResourceCapabilities.base + 8) |
          ComputeResourceCapabilities.sharedVectorAtomics)
    )
    require(
      enabled.requiredDiscovery.filterNot(_._1 == ComputeResourceCapabilities.base + 8) ==
        base.requiredDiscovery.filterNot(_._1 == ComputeResourceCapabilities.base + 8)
    )
    enabled
  }

  val computeStage: NativeAlignmentHostConfig = withComputeAtomics(NativeOwnerHostProfile.target)

  /** Complete source composition. Qualification requires fresh RTL and actual execution; neither earlier owner
    * factory's evidence applies to this host.
    */
  val target: NativeAlignmentHostConfig = {
    val base = NativeOwnerHostProfile.target
    withComputeAtomics(base.copy(native = base.native.copy(nativeGeometry = true), nativeGeometryTransport = true))
  }
  val sampleStageId = id + "-sample-stage"
  val sampleStageName = "geometry-compute-sample"
  // A new factory with an explicit presence record. The 104-word target remains frozen.
  val sampleStage: NativeAlignmentHostConfig = target.copy(
    native = target.native.copy(sampleShading = true),
    tessellationFragmentImages = true,
    tessellationSampleShading = true
  )
  require(
    sampleStage.tessellationFragmentImages && sampleStage.tessellationSampleShading &&
      sampleStage.copy(
        native = target.native,
        tessellationFragmentImages = false,
        tessellationSampleShading = false
      ) == target &&
      sampleStage.nativeSampleTransport && sampleStage.requiredDiscovery.size == 112 &&
      sampleStage.requiredDiscovery.toMap.apply(0x368) == 0x1fffff &&
      sampleStage.native.payload == target.native.payload &&
      sampleStage.execution == target.execution,
    "sample stage preserves complete owner resources"
  )

  val sampleCoverageStageId = id + "-sample-coverage-stage"
  val sampleCoverageStageName = sampleStageName + "-coverage"
  val sampleCoverageStage: NativeAlignmentHostConfig = sampleStage.copy(nativeSampleAlphaToCoverage = true)
  val sampleInterpolationStageId = id + "-sample-interpolation-stage"
  val sampleInterpolationStageName = sampleStageName + "-interpolation"
  val sampleInterpolationStage: NativeAlignmentHostConfig =
    sampleCoverageStage.copy(native = sampleCoverageStage.native.copy(fragmentInterpolation = true))
  val sampleRasterMaskStageId = id + "-sample-raster-mask-stage"
  val sampleRasterMaskStageName = sampleStageName + "-raster-mask"
  val sampleRasterMaskStage: NativeAlignmentHostConfig =
    sampleInterpolationStage.copy(native = sampleInterpolationStage.native.copy(rasterSampleMask = true))
  val samplePixelMaskStageId = id + "-sample-pixel-mask-stage"
  val samplePixelMaskStageName = sampleStageName + "-pixel-mask"
  val samplePixelMaskStage: NativeAlignmentHostConfig =
    sampleRasterMaskStage.copy(native =
      sampleRasterMaskStage.native.copy(
        fragmentPixelMask = true,
        vertex = sampleRasterMaskStage.native.vertex.copy(clipPolygonCoverage = true)
      )
    )

  val sampleCenterCoverageStageId = id + "-sample-center-coverage-stage"
  val sampleCenterCoverageStageName = sampleStageName + "-center-coverage"
  val sampleCenterCoverageStage: NativeAlignmentHostConfig =
    samplePixelMaskStage.copy(native = samplePixelMaskStage.native.copy(rasterCenterCoverage = true))

  // The ordinary transport carries sample planes. Joint geometry uses its
  // existing pixel-rate fragment input through the same resource fabric.
  val sampleJointGeometryStage: NativeAlignmentHostConfig = sampleCenterCoverageStage.copy(
    imageFloatExchange = true,
    tessellationSampleShading = false,
    tessellationUniforms = true,
    jointTessellationGeometryNative = true,
    jointGeometryMaskControl = true,
    jointGeometryFeedback = true,
    jointGeometryCheckedTextures = true
  )
  val sampleShadedJointGeometryStage: NativeAlignmentHostConfig =
    sampleJointGeometryStage.copy(tessellationSampleShading = true)

  // The existing GSS6/GJP6 profile remains usable by earlier clients.
  val orderedDitherJointGeometryStage: NativeAlignmentHostConfig = {
    val base = sampleShadedJointGeometryStage
    base.copy(native = base.native.copy(storage = base.native.storage.copy(orderedDither = true)))
  }

  // Keep ordinary GIR2 publication independent of the joint shader interface.
  val fragmentBufferJointGeometryStage: NativeAlignmentHostConfig = {
    val base = orderedDitherJointGeometryStage
    base.copy(native = base.native.copy(fragmentBuffers = true))
  }

  val boundedVertexJointGeometryStage: NativeAlignmentHostConfig = {
    val base = fragmentBufferJointGeometryStage
    val vertex = base.native.vertex
    base.copy(native = base.native.copy(vertex = vertex.copy(input = vertex.input.copy(attributeBounds = true))))
  }

  val boundedTexelJointGeometryStage: NativeAlignmentHostConfig =
    boundedVertexJointGeometryStage.copy(graphicsTexelFetchBoundsAvailable = true)

  // Keep discovery opt-in. Submission owners still choose each policy separately.
  val boundedResourceJointGeometryStage: NativeAlignmentHostConfig =
    boundedTexelJointGeometryStage.copy(
      computeBufferBoundsAvailable = true,
      imageDimensionsAvailable = true,
      computeTexelFetchBoundsAvailable = true,
      graphicsUniformBoundsAvailable = true
    )

  val imageFloatStageId = id + "-image-float-stage"
  val imageFloatStageName = "geometry-compute-sample-image-float"
  // Separate source-selected factory. Existing sample discovery stays frozen.
  val imageFloatStage: NativeAlignmentHostConfig = sampleStage.copy(imageFloatExchange = true)
  require(
    imageFloatStage.copy(imageFloatExchange = false) == sampleStage &&
      imageFloatStage.requiredDiscovery.size == 112 &&
      imageFloatStage.requiredDiscovery.toMap.apply(0x368) == 0x3fffff &&
      imageFloatStage.requiredDiscovery.filterNot(_._1 == 0x368) ==
      sampleStage.requiredDiscovery.filterNot(_._1 == 0x368),
    "float exchange stage preserves every complete sample owner resource"
  )

  val tessellationUniformStageId = id + "-tessellation-uniform-stage"
  val tessellationUniformStageName = imageFloatStageName + "-tessellation-uniform"
  val tessellationUniformStage: NativeAlignmentHostConfig = imageFloatStage.copy(tessellationUniforms = true)
  require(
    tessellationUniformStage.requiredDiscovery == imageFloatStage.requiredDiscovery,
    "the checked tessellation uniform factory uses the existing discovery contract"
  )

  require(
    target.requiredDiscovery.size == 104 &&
      target.requiredDiscovery.toMap.apply(0x368) == 0xfffff &&
      target.native.transformFeedback && target.native.engines == 4 &&
      target.native.renderTargetExtent.contains((2048, 2048)) &&
      target.native.pagedCapacity == 65536 && target.native.payload.get.capacityBytes == 524288,
    "complete owner composition retains the full native API and all resource transports"
  )
}
