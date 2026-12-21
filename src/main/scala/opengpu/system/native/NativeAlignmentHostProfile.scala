package opengpu.system

import opengpu.command.ComputeIndirectCapabilities
import opengpu.config.{ComputeResourceProfile, GpuConfig}
import opengpu.graphics._

/** One connected feature set for the alignment host. This contract reports native execution paths, not GLES conformance
  * or ordinary geometry draws. Small configurations exercise the same connections in routine tests; only
  * NativeAlignmentHostProfile.target defines the product configuration.
  */
final case class NativeAlignmentHostConfig(
    graphics: GraphicsConfig,
    execution: GpuConfig,
    computeUnits: Int,
    native: NativeBinnedGraphicsConfig,
    transactionsPerCu: Int = 16,
    axiDataBytes: Int = 32,
    nativeProtectedSources: Boolean = false,
    nativeGeometryTransport: Boolean = false,
    tessellationFragmentImages: Boolean = false,
    tessellationSampleShading: Boolean = false,
    imageFloatExchange: Boolean = false,
    tessellationUniforms: Boolean = false,
    jointTessellationNative: Boolean = false,
    jointTessellationGeometryNative: Boolean = false,
    jointGeometryMaskControl: Boolean = false,
    jointGeometryFeedback: Boolean = false,
    jointGeometryCheckedTextures: Boolean = false,
    nativeSampleAlphaToCoverage: Boolean = false,
    computeBufferBoundsAvailable: Boolean = false,
    imageDimensionsAvailable: Boolean = false,
    computeTexelFetchBoundsAvailable: Boolean = false,
    graphicsTexelFetchBoundsAvailable: Boolean = false,
    graphicsUniformBoundsAvailable: Boolean = false
) {
  require(
    computeUnits > 0 && transactionsPerCu >= 16,
    "the integrated resource paths require sixteen CU transaction IDs"
  )
  require(native.transformFeedback, "primitive queries require native feedback ownership")
  require(native.translateImageViews, "the alignment host requires translated native image views")
  require(
    native.payload.nonEmpty && native.payload.get.owners == native.engines + 1,
    "native and tessellation renderers require the complete shared payload owner set"
  )

  require(
    !graphicsUniformBoundsAvailable || nativeProtectedSources,
    "graphics uniform bounds require protected native sources"
  )
  require(
    !graphicsTexelFetchBoundsAvailable || nativeProtectedSources,
    "graphics texel fetch bounds require protected native sources"
  )
  require(
    !native.vertex.input.attributeBounds || nativeProtectedSources,
    "vertex bounds require protected native sources"
  )
  require(
    !nativeProtectedSources || native.descriptorPreflight,
    "protected native source discovery requires complete descriptor preflight"
  )
  require(
    !nativeGeometryTransport || (nativeProtectedSources && native.nativeGeometry),
    "geometry transport discovery requires the actual protected layered native pipeline"
  )

  val nativeSampleTransport: Boolean = native.sampleShading
  require(
    !nativeSampleTransport || nativeGeometryTransport,
    "sample transport requires the complete protected layered host"
  )
  require(!nativeSampleAlphaToCoverage || nativeSampleTransport, "GSS2 requires the protected sample-plane pipeline")
  require(!native.fragmentInterpolation || nativeSampleAlphaToCoverage, "GSS3 requires the GSS2 services")

  require(
    !tessellationSampleShading || native.sampleShading,
    "tessellation sample shading requires the complete sample transport"
  )
  private val jointTessellationProfile = Option
    .when(jointTessellationNative)(
      TessellationJointHostProtocol.profileFor(
        graphics,
        execution,
        computeUnits,
        native,
        execution.enableFpu,
        tessellationSampleShading,
        native.transformFeedback
      )
    )
    .flatten
  require(
    !(jointTessellationNative && jointTessellationGeometryNative),
    "joint geometry and legacy joint tessellation modes are mutually exclusive"
  )
  require(
    !jointTessellationNative ||
      (nativeProtectedSources && tessellationUniforms && jointTessellationProfile.nonEmpty),
    "joint tessellation requires the verified protected two-CU profile and checked uniforms"
  )
  private val jointTessellationGeometryProfile = Option
    .when(jointTessellationGeometryNative)(
      TessellationJointGeometryHostProtocol.profileFor(
        graphics,
        execution,
        computeUnits,
        native,
        execution.enableFpu,
        tessellationSampleShading,
        jointGeometryMaskControl,
        jointGeometryFeedback,
        jointGeometryCheckedTextures
      )
    )
    .flatten
  require(
    !jointGeometryMaskControl ||
      (jointTessellationGeometryProfile.nonEmpty && nativeGeometryTransport),
    "joint geometry pixel masks require the protected geometry transport profile"
  )
  require(
    !jointGeometryFeedback || (jointGeometryMaskControl && jointTessellationGeometryProfile.nonEmpty),
    "joint feedback requires the exact protected geometry feedback profile"
  )
  require(!jointGeometryCheckedTextures || (jointGeometryFeedback && jointTessellationGeometryProfile.nonEmpty))
  require(
    !jointTessellationGeometryNative ||
      (nativeProtectedSources && tessellationUniforms && jointTessellationGeometryProfile.nonEmpty),
    "joint geometry requires an exact protected profile and checked uniforms"
  )

  private def block(base: Int, words: Seq[BigInt]): Vector[(Int, BigInt)] =
    words.zipWithIndex.map { case (word, index) => (base + 4 * index, word) }.toVector

  /** Keep this list in the fixture wire order, with GCR1/GNC3 first. Every listed block is supplied by a path enabled
    * in NativeAlignmentHostSystemAxi.
    */
  val requiredDiscovery: Vector[(Int, BigInt)] =
    block(
      ComputeResourceCapabilities.base,
      ComputeResourceCapabilities.words(
        ComputeResourceProfile(execution, computeUnits, axiDataBytes),
        imageAvailable = true,
        storageAvailable = true,
        computeUniformAvailable = true,
        computeTextureAvailable = true,
        atomicCounterAvailable = true,
        imageAtomicAvailable = true,
        storageAtomicAvailable = true,
        tessellationAvailable = !jointTessellationNative && !jointTessellationGeometryNative,
        tessellationFeedbackAvailable = !jointTessellationNative && !jointTessellationGeometryNative,
        nativeAdvancedBlendAvailable = native.storage.nativeAdvancedDraws,
        nativeDescriptorPreflightAvailable = native.descriptorPreflight,
        nativeProtectedSourcesAvailable = nativeProtectedSources,
        nativeGeometryTransportAvailable = nativeGeometryTransport,
        nativeSampleTransportAvailable = nativeSampleTransport,
        imageFloatExchangeAvailable = imageFloatExchange,
        jointTessellationAvailable = jointTessellationNative,
        jointTessellationGeometryAvailable = jointTessellationGeometryNative,
        checkedComputeTexturesAvailable = jointGeometryCheckedTextures,
        computeBufferBoundsAvailable = computeBufferBoundsAvailable,
        imageDimensionsAvailable = imageDimensionsAvailable,
        computeTexelFetchBoundsAvailable = computeTexelFetchBoundsAvailable
      )
    ) ++
      block(0x160, NativeBinnedGraphicsCapabilities.words(native, computeUnits, graphics)) ++
      block(ComputeIndirectCapabilities.base, ComputeIndirectCapabilities.words(execution)) ++
      block(NativeVisibilityQueryCapabilities.base, NativeVisibilityQueryCapabilities.words) ++
      block(
        NativeTransformFeedbackCapabilities.base,
        NativeTransformFeedbackCapabilities.words(5 + 4 * native.vertex.varyings)
      ) ++
      block(NativePrimitiveQueryCapabilities.base, NativePrimitiveQueryCapabilities.words) ++
      block(NativeUniformCapabilities.base, NativeUniformCapabilities.hostWords(graphicsUniformBoundsAvailable)) ++
      (if (native.storage.nativeAdvancedDraws)
         block(NativeAdvancedBlendCapabilities.base, NativeAdvancedBlendCapabilities.words)
       else Vector.empty) ++
      (if (native.descriptorPreflight)
         block(
           NativeDescriptorPreflightCapabilities.base,
           NativeDescriptorPreflightCapabilities
             .hostWords(native.fragmentBuffers, native.vertex.input.attributeBounds, graphicsTexelFetchBoundsAvailable)
         )
       else Vector.empty) ++
      (if (nativeProtectedSources)
         block(NativeShaderExecutionCapabilities.base, NativeShaderExecutionCapabilities.words)
       else Vector.empty) ++
      (if (nativeGeometryTransport)
         block(NativeGeometryTransportCapabilities.base, NativeGeometryTransportCapabilities.words)
       else Vector.empty) ++
      (if (nativeSampleTransport)
         block(
           NativeSampleTransportCapabilities.base,
           NativeSampleTransportCapabilities
             .wordsFor(
               nativeSampleAlphaToCoverage,
               native.fragmentInterpolation,
               native.rasterSampleMask,
               native.fragmentPixelMask,
               native.rasterCenterCoverage,
               native.storage.orderedDither
             )
         )
       else Vector.empty) ++
      jointTessellationProfile.toVector.flatMap(p => block(TessellationJointHostProtocol.profileBase, p.words)) ++
      jointTessellationGeometryProfile.toVector.flatMap(p =>
        block(TessellationJointGeometryHostProtocol.profileBase, p.words)
      )
  private val discoveryWords =
    72 + (if (native.storage.nativeAdvancedDraws) 8
          else 0) + (if (native.descriptorPreflight) 8
                     else 0) + (if (nativeProtectedSources) 8 else 0) + (if (nativeGeometryTransport) 8
                                                                         else
                                                                           0) + (if (nativeSampleTransport) 8 else 0) +
      jointTessellationProfile.size * TessellationJointHostProtocol.profileWordCount +
      jointTessellationGeometryProfile.size * TessellationJointGeometryHostProtocol.profileWordCount
  require(
    requiredDiscovery.size == discoveryWords &&
      requiredDiscovery.map(_._1).distinct.size == discoveryWords,
    "the integrated configuration requires its complete distinct discovery words"
  )
}

object NativeAlignmentHostProfile {
  val id = "two-cu-vga60-v2"
  val targetFps = 60
  val target: NativeAlignmentHostConfig = NativeAlignmentHostConfig(
    GraphicsConfig(screenWidth = 640, screenHeight = 480),
    GpuConfig(l2Sets = 512, l2StoreEntries = 8),
    computeUnits = 2,
    native = NativeBinnedGraphicsConfig.fourEngineApiExtent.copy(transformFeedback = true)
  )
  val protectedTessellationTarget: NativeAlignmentHostConfig = target.copy(
    native = target.native.copy(preflightDescriptors = true),
    nativeProtectedSources = true,
    tessellationUniforms = true,
    jointTessellationNative = true
  )
  val protectedJointGeometryTarget: NativeAlignmentHostConfig = target.copy(
    native = target.native.copy(preflightDescriptors = true, nativeGeometry = true),
    nativeProtectedSources = true,
    nativeGeometryTransport = true,
    tessellationUniforms = true,
    jointTessellationGeometryNative = true
  )
  require(
    protectedJointGeometryTarget.requiredDiscovery.size == 100 &&
      protectedJointGeometryTarget.requiredDiscovery.toMap.apply(0x368) == 0x8b67ff &&
      protectedJointGeometryTarget.requiredDiscovery.takeRight(4) ==
      TessellationJointGeometryHostProtocol.profileWords.zipWithIndex.map { case (word, index) =>
        (TessellationJointGeometryHostProtocol.profileBase + 4 * index, word)
      },
    "protected joint geometry requires the exact GJP2 discovery profile"
  )
  val protectedJointGeometryPixelMaskTarget: NativeAlignmentHostConfig =
    protectedJointGeometryTarget.copy(jointGeometryMaskControl = true)
  val protectedJointGeometryFeedbackTarget: NativeAlignmentHostConfig =
    protectedJointGeometryPixelMaskTarget.copy(jointGeometryFeedback = true)
  // This frozen product target leaves ordinary native GS and advanced blend
  // disabled. An advanced-enabled custom transport configuration is not v2
  // product qualification and reports its additional GAB1 discovery record.
  // Native fragment images are enabled; patch shader image tasks are not routed.
  val nativeGeometryDraw = false
  val nativeAdvancedBlend = false
  val nativePatchShaderImages = false
}

/** The feature flags and the discovery contract above describe this same host. */
class NativeAlignmentHostSystemAxi(
    profile: NativeAlignmentHostConfig,
    useBlackBoxes: Boolean = false,
    exposePerformance: Boolean = false,
    exposeJointPatchReplies: Boolean = false
) extends GpuHostSystemAxi(
      profile.graphics,
      profile.execution,
      numComputeUnits = profile.computeUnits,
      transactionsPerCu = profile.transactionsPerCu,
      fragCore = true,
      sharedGraphics = true,
      parallelGraphics = true,
      useBlackBoxes = useBlackBoxes,
      enableFpuBackend = true,
      exposePerformance = exposePerformance,
      memoryAxiDataBytes = profile.axiDataBytes,
      nativeBinnedGraphics = Some(profile.native),
      visibilityQueries = true,
      primitiveQueries = true,
      enableIndirectCompute = true,
      imageAvailable = true,
      storageAvailable = true,
      computeUniformAvailable = true,
      computeTextureAvailable = true,
      atomicCounterAvailable = true,
      imageAtomicAvailable = true,
      storageAtomicAvailable = true,
      imageFloatExchangeAvailable = profile.imageFloatExchange,
      nativeFragmentImages = true,
      tessellationNative = true,
      nativeProtectedSources = profile.nativeProtectedSources,
      nativeGeometryTransport = profile.nativeGeometryTransport,
      nativeSampleTransport = profile.nativeSampleTransport,
      nativeSampleAlphaToCoverage = profile.nativeSampleAlphaToCoverage,
      tessellationFragmentImages = profile.tessellationFragmentImages,
      tessellationSampleShading = profile.tessellationSampleShading,
      tessellationUniforms = profile.tessellationUniforms,
      jointTessellationNative = profile.jointTessellationNative,
      jointTessellationGeometryNative = profile.jointTessellationGeometryNative,
      jointGeometryMaskControl = profile.jointGeometryMaskControl,
      jointGeometryFeedback = profile.jointGeometryFeedback,
      exposeJointPatchReplies = exposeJointPatchReplies,
      jointGeometryCheckedTextures = profile.jointGeometryCheckedTextures,
      computeBufferBoundsAvailable = profile.computeBufferBoundsAvailable,
      imageDimensionsAvailable = profile.imageDimensionsAvailable,
      computeTexelFetchBoundsAvailable = profile.computeTexelFetchBoundsAvailable,
      graphicsTexelFetchBoundsAvailable = profile.graphicsTexelFetchBoundsAvailable,
      graphicsUniformBoundsAvailable = profile.graphicsUniformBoundsAvailable
    )
