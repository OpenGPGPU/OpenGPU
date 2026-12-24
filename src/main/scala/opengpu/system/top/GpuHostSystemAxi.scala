package opengpu.system

import chisel3._
import chisel3.util._
import opengpu.config.{GpuConfig, MobileGpuConfig}
import opengpu.core.memory.{
  CacheLineInvalidate,
  ComputeMemoryRequest,
  ComputeMemoryResponse,
  TranslatedLineClient,
  TranslatedWordClient
}
import opengpu.graphics.{
  GraphicsConfig,
  TextureUnit,
  MemoryTileBinRenderPipeline,
  NativeTypedGraphicsConfig,
  MemoryNativeTypedGraphicsPipeline,
  NativeBinnedGraphicsConfig,
  MemoryNativeBinnedGraphicsPipeline,
  NativeBinnedGraphicsCapabilities,
  TypedVertexBinImagePipeline,
  NativeBinnedCompletionInfo,
  NativeRgba8TextureRendererPorts,
  NativeRgba8TexturePool,
  TessellationJointGeometryHostProtocol,
  TessellationJointHostProtocol
}
import opengpu.graphics.tessellation.{TessellationPatchReplyQualification, TessellationPatchReplyTestIO}

/** Optional simulation counters; the default product port list is unchanged. */
class GpuHostPerformanceCounters extends Bundle {
  val system = new GpuPerformanceCounters
  val omStallCycles = UInt(64.W)
  val omConflictCycles = UInt(64.W)
  val rasterStallCycles = UInt(64.W)
  val fragmentPhaseWorkerCycles = Vec(6, UInt(64.W))
  val stagingOutstandingCycles = UInt(64.W)
  val stagingBlockedCycles = UInt(64.W)
  val fragmentOutputBlockedCycles = UInt(64.W)

  /** Packed per-cycle events for run-length-encoded simulation traces. */
  val fragmentTrace = UInt(64.W)
  val stagingReadBytes = UInt(64.W)
  val stagingWriteBytes = UInt(64.W)
  val payloadAllocations = UInt(64.W)
  val payloadSpills = UInt(64.W)
  val payloadReleases = UInt(64.W)
  val payloadStagingReadBytes = UInt(64.W)
  val payloadStagingWriteBytes = UInt(64.W)
  val payloadReservedBytes = UInt(32.W)
  val payloadPeakReservedBytes = UInt(32.W)
  val payloadPinsActive = UInt(32.W)
  val payloadReleaseBlocked = UInt(32.W)
  val payloadDataOffers = UInt(32.W)
  val activeComputeUnits = UInt(32.W)

  /** Binned fragment clients only; excludes geometry and host compute work. */
  val activeNativeFragmentCUs = UInt(32.W)

  /** Fragment workgroups using every lane/warp in the execution profile. */
  val activeNativeFullFragmentCUs = UInt(32.W)

  /** Peaks since native binned command admission; excludes geometry/compute. */
  val peakNativeFragmentCUs = UInt(32.W)
  val peakNativeFullFragmentCUs = UInt(32.W)
  val maxGraphicsLocalX = UInt(16.W)
  val lowerReadBytes = UInt(64.W)
  val lowerWriteBytes = UInt(64.W)
  val textureWordReads = UInt(64.W)
  val textureLineReads = UInt(64.W)
  val nativeTextureGroups = UInt(64.W)
  val nativeTextureDataReads = Vec(8, UInt(64.W))
  val nativeTexturePageWalks = Vec(8, UInt(64.W))
  val translationStallCycles = Vec(4, UInt(64.W))
  val translationMisses = Vec(4, UInt(64.W))
  val walkCycles = Vec(4, UInt(64.W))
  val binAcceptedSamples = Vec(4, UInt(64.W))
  val binCommittedSamples = Vec(4, UInt(64.W))
  val binFourSampleCycles = Vec(4, UInt(64.W))
}

/** Product GPU top for SoC integration.
  *
  * Connects the CPU-facing [[GpuHostAxi]], the [[GpuSystem]] execution subsystem and the selected graphics pipeline.
  * [[ComputeMemoryAxiMaster]] carries lower-memory traffic from the shared L2 to the SoC fabric.
  *
  * CPU and GPU L2 caches are separate. The AXI memory master carries GPU L2 lower-memory traffic to the SoC fabric and
  * shared DRAM; the control slave provides no CPU data-access path into the GPU L2. Coherence below is limited to GPU
  * clients and does not snoop CPU caches.
  *
  * The graphics host's eight-ID cache-line port and the compute/DMA clients share one lower-memory port.
  * Command-buffer, framebuffer and texture word clients are adapted internally. The graphics shader is an additional
  * coherent L2 client, including private-cache invalidation and global atomic channels, so the top exposes only one
  * lower-memory port.
  */
class GpuHostSystemAxi(
    graphicsConfig: GraphicsConfig = GraphicsConfig(),
    gpuConfig: GpuConfig = GpuConfig(),
    numComputeUnits: Int = 1,
    commandIdWidth: Int = 8,
    transactionsPerCu: Int = 4,
    fragCore: Boolean = false,
    vertCore: Boolean = false,
    deviceId: Int = 0x4755,
    version: Int = 0x0002,
    useBlackBoxes: Boolean = false,
    enableFpuBackend: Boolean = false,
    instructionCacheSets: Int = 64,
    instructionCacheWays: Int = 2,
    instructionCacheMissEntries: Int = 4,
    vectorCacheSets: Int = 64,
    vectorCacheWays: Int = 2,
    memoryAxiDataBytes: Int = 8,
    exposePerformance: Boolean = false,
    graphicsGpuConfig: Option[GpuConfig] = None,
    sharedGraphics: Boolean = false,
    parallelGraphics: Boolean = false,
    coalesceFramebufferWrites: Boolean = false,
    bufferCommandReads: Boolean = false,
    bufferTextureReads: Boolean = false,
    persistentAttachments: Boolean = false,
    tileStoreCredits: Int = opengpu.config.MobileGpuConfig().attachmentStoreCredits,
    binnedRendering: Option[MobileGpuConfig] = None,
    typedGraphics: Option[NativeTypedGraphicsConfig] = None,
    nativeBinnedGraphics: Option[NativeBinnedGraphicsConfig] = None,
    visibilityQueries: Boolean = false,
    primitiveQueries: Boolean = false,
    enableIndirectCompute: Boolean = false,
    fragmentWorkerCount: Int = 0,
    imageAvailable: Boolean = false,
    storageAvailable: Boolean = false,
    computeUniformAvailable: Boolean = false,
    computeTextureAvailable: Boolean = false,
    atomicCounterAvailable: Boolean = false,
    tessellationNative: Boolean = false,
    nativeFragmentImages: Boolean = false,
    imageAtomicAvailable: Boolean = false,
    storageAtomicAvailable: Boolean = false,
    nativeProtectedSources: Boolean = false,
    nativeGeometryTransport: Boolean = false,
    nativeSampleTransport: Boolean = false,
    tessellationFragmentImages: Boolean = false,
    tessellationSampleShading: Boolean = false,
    imageFloatExchangeAvailable: Boolean = false,
    tessellationUniforms: Boolean = false,
    jointTessellationNative: Boolean = false,
    jointTessellationGeometryNative: Boolean = false,
    jointGeometryMaskControl: Boolean = false,
    jointGeometryFeedback: Boolean = false,
    exposeJointPatchReplies: Boolean = false,
    jointGeometryCheckedTextures: Boolean = false,
    nativeSampleAlphaToCoverage: Boolean = false,
    computeBufferBoundsAvailable: Boolean = false,
    graphicsUniformBoundsAvailable: Boolean = false,
    imageDimensionsAvailable: Boolean = false,
    computeTexelFetchBoundsAvailable: Boolean = false,
    graphicsTexelFetchBoundsAvailable: Boolean = false
) extends RawModule {
  require(
    !(jointTessellationNative && jointTessellationGeometryNative),
    "joint geometry and legacy joint tessellation modes are mutually exclusive"
  )
  require(
    !jointTessellationGeometryNative ||
      (tessellationNative && tessellationUniforms && nativeProtectedSources),
    "joint geometry requires the protected native source and checked tessellation uniform routes"
  )
  require(!exposeJointPatchReplies || jointTessellationGeometryNative)
  require(
    !jointGeometryCheckedTextures ||
      (jointTessellationGeometryNative && jointGeometryFeedback && nativeBinnedGraphics.exists(_.groupedTexture))
  )
  require(
    !jointTessellationNative || (tessellationNative && tessellationUniforms && nativeProtectedSources),
    "joint tessellation requires the protected native source and checked tessellation uniform routes"
  )
  private val legacyTessellationNative =
    tessellationNative && !jointTessellationNative && !jointTessellationGeometryNative
  require(
    !tessellationUniforms || tessellationNative,
    "checked tessellation uniforms require the native three-domain owner"
  )
  require(
    !tessellationFragmentImages || (tessellationNative && nativeFragmentImages),
    "tessellation fragment images require the actual shared image path"
  )
  require(
    !tessellationSampleShading || (tessellationNative && nativeSampleTransport),
    "tessellation sample shading requires the actual sample-plane path"
  )
  require(!imageAtomicAvailable || imageAvailable, "image atomics require image execution")
  require(!imageFloatExchangeAvailable || imageAtomicAvailable, "float image exchange requires image atomic execution")
  require(!storageAtomicAvailable || storageAvailable, "storage atomics require storage execution")
  private val nativeFragmentBuffers = nativeBinnedGraphics.exists(_.fragmentBuffers)
  require(
    !nativeFragmentBuffers || (nativeFragmentImages && storageAvailable && atomicCounterAvailable),
    "fragment buffer publication requires native image, storage and counter execution"
  )
  require(
    !nativeFragmentImages || (imageAvailable && nativeBinnedGraphics.nonEmpty && sharedGraphics),
    "native fragment images require an image-enabled shared-CU binned host"
  )
  require(!imageAvailable || transactionsPerCu >= 8, "image execution reserves eight CU transaction IDs")
  require(!storageAvailable || transactionsPerCu >= 16, "storage execution reserves sixteen CU transaction IDs")
  require(
    !computeUniformAvailable || transactionsPerCu >= 16,
    "compute uniform execution reserves sixteen CU transaction IDs"
  )
  require(
    !computeTextureAvailable || transactionsPerCu >= 16,
    "compute texture execution reserves sixteen CU transaction IDs"
  )
  require(
    !atomicCounterAvailable || transactionsPerCu >= 16,
    "atomic counter execution reserves sixteen CU transaction IDs"
  )
  private val shaderConfig = graphicsGpuConfig.getOrElse(gpuConfig)
  private val nativeExecutionLimits = typedGraphics.nonEmpty || nativeBinnedGraphics.nonEmpty
  require(
    !nativeGeometryTransport || (nativeProtectedSources && nativeBinnedGraphics.exists(_.nativeGeometry)),
    "GGS1 discovery requires the actual protected layered native geometry pipeline"
  )
  require(
    nativeSampleTransport == nativeBinnedGraphics.exists(_.sampleShading) &&
      (!nativeSampleTransport || nativeGeometryTransport),
    "sample discovery must match the actual protected sample-plane pipeline"
  )
  require(!nativeSampleAlphaToCoverage || nativeSampleTransport, "GSS2 requires the protected sample-plane pipeline")
  require(
    !nativeBinnedGraphics.exists(_.fragmentInterpolation) || nativeSampleAlphaToCoverage,
    "GSS3 requires the GSS2 services"
  )
  require(
    !nativeProtectedSources || (nativeBinnedGraphics.exists(n =>
      n.descriptorPreflight &&
        n.translateImageViews
    ) && sharedGraphics && version >= 2),
    "native protected source discovery requires translated preflight and the shared native shader path"
  )
  private val nativeFeedback =
    typedGraphics.exists(_.transformFeedback) || nativeBinnedGraphics.exists(_.transformFeedback)
  require(!jointGeometryFeedback || (jointTessellationGeometryNative && nativeFeedback))
  private val jointTessellationProfile = nativeBinnedGraphics.filter(_ => jointTessellationNative).flatMap { n =>
    TessellationJointHostProtocol.profileFor(
      graphicsConfig,
      gpuConfig,
      numComputeUnits,
      n,
      enableFpuBackend && gpuConfig.enableFpu,
      tessellationSampleShading,
      nativeFeedback
    )
  }
  private val jointTessellationGeometryProfile =
    nativeBinnedGraphics.filter(_ => jointTessellationGeometryNative).flatMap { n =>
      TessellationJointGeometryHostProtocol.profileFor(
        graphicsConfig,
        gpuConfig,
        numComputeUnits,
        n,
        enableFpuBackend && gpuConfig.enableFpu,
        tessellationSampleShading,
        jointGeometryMaskControl,
        jointGeometryFeedback,
        jointGeometryCheckedTextures
      )
    }
  require(
    !jointGeometryMaskControl ||
      (jointTessellationGeometryProfile.nonEmpty && nativeGeometryTransport),
    "joint geometry pixel masks require the protected geometry transport profile"
  )
  require(
    !tessellationNative || nativeBinnedGraphics.nonEmpty,
    "internal tessellation host integration requires native binned graphics"
  )
  require(!primitiveQueries || nativeFeedback, "primitive queries require native transform feedback")
  private val externalRender = binnedRendering.nonEmpty || typedGraphics.nonEmpty || nativeBinnedGraphics.nonEmpty
  // ABI v3 advertises the clip-derived depth format only for the private
  // legacy vertex renderer. Other profiles must not expose that capability.
  require(
    version < 3 || (vertCore && !graphicsConfig.tileBinning &&
      !graphicsConfig.tileAttachments && !persistentAttachments && !externalRender &&
      !sharedGraphics && !parallelGraphics),
    "ABI v3 requires the private legacy vertex renderer with clip depth"
  )
  require(
    fragmentWorkerCount >= 0 && (fragmentWorkerCount == 0 || (parallelGraphics && !externalRender)),
    "explicit fragment workers select the legacy parallel renderer; native profiles retain their own clients"
  )
  require(
    !visibilityQueries || typedGraphics.nonEmpty || nativeBinnedGraphics.nonEmpty,
    "visibility queries require native typed or native binned rendering"
  )
  require(
    Seq(binnedRendering.nonEmpty, typedGraphics.nonEmpty, nativeBinnedGraphics.nonEmpty).count(identity) <= 1,
    "select one native render submission ABI"
  )
  if (typedGraphics.nonEmpty || nativeBinnedGraphics.nonEmpty) {
    require(
      fragCore && sharedGraphics && parallelGraphics && !vertCore && !persistentAttachments,
      "native typed graphics uses the general vertex/fragment clients on the shared CU pool"
    )
    require(shaderConfig == gpuConfig && graphicsConfig.maxSampleCount == 4)
    require(
      !bufferCommandReads && !bufferTextureReads && !coalesceFramebufferWrites,
      "legacy word buffering does not apply to native typed graphics"
    )
  }
  nativeBinnedGraphics.foreach(n =>
    n.payload.foreach(q =>
      require(
        q.owners == n.engines + 1,
        "native binned host connects one vertex and one payload producer per image engine"
      )
    )
  )
  require(numComputeUnits > 0)
  require(
    !persistentAttachments || (!bufferTextureReads && !coalesceFramebufferWrites),
    "persistent texture buffering and framebuffer combining need response-aligned fault ownership"
  )
  require(
    !persistentAttachments || !fragCore || sharedGraphics,
    "programmable persistent jobs use the shared system CU pool"
  )
  require(shaderConfig.xLen == gpuConfig.xLen, "graphics and compute CUs must use the same address width")
  require(!vertCore || fragCore, "vertex-core graphics requires fragment-core graphics")
  require(!sharedGraphics || fragCore, "shared graphics requires programmable fragment graphics")
  require(!parallelGraphics || sharedGraphics, "parallel graphics requires shared graphics")
  require(
    !sharedGraphics || (shaderConfig.lanes == gpuConfig.lanes &&
      shaderConfig.warps == gpuConfig.warps),
    "shared graphics and compute must use the same lane/warp shader ABI"
  )
  binnedRendering.foreach { mobile =>
    mobile.validateImplementedGraphics(graphicsConfig)
    require(shaderConfig == gpuConfig, "binned host resource discovery must use the system execution profile")
    require(
      !persistentAttachments && !vertCore && graphicsConfig.tileAttachments && graphicsConfig.tileSize == 16 && !graphicsConfig.tileBinning
    )
    require(
      mobile.execution == gpuConfig && mobile.computeUnits == numComputeUnits && mobile.axiBytes == memoryAxiDataBytes,
      "binned host must use the system execution, CU and AXI configuration"
    )
    require(!fragCore || sharedGraphics, "binned programmable jobs use the shared system CUs")
    require(
      !bufferCommandReads && !bufferTextureReads && !coalesceFramebufferWrites,
      "legacy word-port buffering options do not apply to the binned line engine"
    )
  }
  private val localPayload = binnedRendering
    .filter(_ => fragCore && sharedGraphics && parallelGraphics)
    .flatMap(_.shaderPayload)
    .orElse(typedGraphics.flatMap(_.payload))
    .orElse(nativeBinnedGraphics.flatMap(_.payload))
  require(
    localPayload.isEmpty || (fragCore && sharedGraphics && parallelGraphics && (typedGraphics.nonEmpty || nativeBinnedGraphics.nonEmpty || binnedRendering
      .exists(_.bankedAttachments))),
    "local payloads require a native shared-CU renderer"
  )
  private val sharedShader =
    if (sharedGraphics)
      Some(SharedCuShaderConfig(numComputeUnits, commandIdWidth, parallelGraphics, localPayload, fragmentWorkerCount))
    else None

  // Kernel-word IDs reserve a worker-scaled staging range followed by four
  // host-DMA IDs. Command, framebuffer and
  // texture word clients each own a translated range plus a PTE-walk range.
  // Staging and DMA walks sit with the other TLB clients.
  private val translatedWordClients = Seq("command", "framebuffer", "texture")
  private val wordPortTransactions = math.max(4, graphicsConfig.omInflight)
  // Each physical sampler has at most four accepted tap reads. Preserve
  // the existing line cache and all global transaction-ID reservations.
  private val textureWordTransactions =
    if (bufferTextureReads)
      math.min(
        wordPortTransactions,
        math.max(16, TextureUnit.maxOutstandingReads * sharedShader.map(_.fragmentWorkers).getOrElse(1))
      )
    else wordPortTransactions
  private val kernelWordTransactions = SharedCuShaderConfig.kernelWordTransactions(sharedShader)
  private val stagingTransactions = SharedCuShaderConfig.stagingTransactions(sharedShader)
  private val dmaTransactions = 4
  private val usedExact =
    kernelWordTransactions +
      wordPortTransactions * translatedWordClients.size * 2 +
      stagingTransactions + dmaTransactions
  private val binnedMemoryIds = binnedRendering
    .map(m =>
      9 + m.binWriteCredits + 2 * m.tileEngines +
        (if (m.binDirectoryTiles > 0) 1 else 0) + m.tileEngines * (2 * (m.attachmentStoreCredits + 1) + 1)
    )
    .getOrElse(0)
  private val baseGraphicsHostTransactions =
    if (nativeBinnedGraphics.nonEmpty) NativeBinnedGraphicsMemoryFabric.transactions(nativeBinnedGraphics.get)
    else if (typedGraphics.nonEmpty) NativeTypedGraphicsMemoryFabric.transactions
    else
      binnedRendering
        .map(m =>
          TileBinHostMemoryFabric.transactions(binnedMemoryIds, m.tileEngines, kernelWordTransactions, fragCore)
        )
        .getOrElse(1 << log2Ceil(usedExact))
  private val groupedNativeTexture =
    typedGraphics.exists(_.groupedTexture) || nativeBinnedGraphics.exists(_.groupedTexture)
  private val cusPerTextureCluster = nativeBinnedGraphics.map(_.cusPerTextureCluster).getOrElse(2)
  private val nativeTextureClusters =
    if (groupedNativeTexture) NativeRgba8TexturePool.clusterCount(numComputeUnits, cusPerTextureCluster) else 0
  private val legacyGraphicsHostTransactions =
    if (groupedNativeTexture)
      NativeRgba8TextureMemoryFabric.transactions(baseGraphicsHostTransactions, nativeTextureClusters)
    else baseGraphicsHostTransactions
  private val tessellationTransactions = nativeBinnedGraphics
    .map { n =>
      if (jointTessellationGeometryNative)
        TessellationJointThreeDomainGeometryJobImage.transactions(
          n.engines,
          n.writeCredits,
          n.pagedCapacity,
          tessellationUniforms,
          jointGeometryCheckedTextures
        )
      else if (jointTessellationNative)
        TessellationJointThreeDomainJobImage.transactions(
          n.engines,
          n.writeCredits,
          n.pagedCapacity,
          tessellationUniforms
        )
      else
        TessellationNativeThreeDomainJobImage.transactions(
          n.engines,
          n.writeCredits,
          n.pagedCapacity,
          tessellationUniforms
        )
    }
    .getOrElse(1)
  private val tessellationPayloadPins = nativeBinnedGraphics
    .map { n =>
      if (jointTessellationGeometryNative) TessellationJointThreeDomainGeometryJobImage.payloadPins(n.engines)
      else if (jointTessellationNative) TessellationJointThreeDomainJobImage.payloadPins(n.engines)
      else TessellationNativeThreeDomainJobImage.payloadPins(n.engines)
    }
    .getOrElse(0)
  private val graphicsHostTransactions =
    if (tessellationNative)
      TessellationHostMemoryFabric.transactions(legacyGraphicsHostTransactions, tessellationTransactions)
    else legacyGraphicsHostTransactions
  private val hostShaderTasksPerClient = nativeBinnedGraphics.map(n => math.max(2, n.engines + 1)).getOrElse(1)
  private val hostShaderPins = 2 * hostShaderTasksPerClient + 2
  private val clientBases: Seq[Int] = translatedWordClients.indices
    .scanLeft(kernelWordTransactions)((base, _) => base + wordPortTransactions)
  private val cbBase = clientBases(0)
  private val fbBase = clientBases(1)
  private val texBase = clientBases(2)
  private val usedGraphicsTransactions = clientBases.last
  private val stagingTlbBase = usedGraphicsTransactions
  private val dmaTlbBase = stagingTlbBase + stagingTransactions
  private val tlbBases: Seq[Int] = translatedWordClients.indices
    .scanLeft(dmaTlbBase + dmaTransactions)((base, _) => base + wordPortTransactions)
  private val graphicsTlbBase = tlbBases(0)
  private val cbTlbBase = tlbBases(1)
  private val fbTlbBase = tlbBases(2)
  private val usedGraphicsTransactionsWithTlb = tlbBases.last
  require(
    externalRender || usedGraphicsTransactionsWithTlb <= graphicsHostTransactions,
    s"graphics host ID budget $graphicsHostTransactions < used " +
      s"$usedGraphicsTransactionsWithTlb"
  )
  private val systemTransactions = GpuSystem.totalMemoryTransactions(
    numComputeUnits,
    transactionsPerCu,
    graphicsHostTransactions,
    enableIndirectCompute
  )
  private val memoryAxiIdWidth = math.max(1, log2Ceil(systemTransactions))
  private val memoryAxiDataWidth = memoryAxiDataBytes * 8

  override def desiredName: String = "GpuHostSystemAxi"

  val io = IO(new Bundle {
    val s_axi_aclk = Input(Clock())
    val s_axi_aresetn = Input(Bool())

    val s_axi_awaddr = Input(UInt(32.W))
    val s_axi_awlen = Input(UInt(8.W))
    val s_axi_awsize = Input(UInt(3.W))
    val s_axi_awburst = Input(UInt(2.W))
    val s_axi_awvalid = Input(Bool())
    val s_axi_awready = Output(Bool())
    val s_axi_wdata = Input(UInt(32.W))
    val s_axi_wstrb = Input(UInt(4.W))
    val s_axi_wlast = Input(Bool())
    val s_axi_wvalid = Input(Bool())
    val s_axi_wready = Output(Bool())
    val s_axi_bresp = Output(UInt(2.W))
    val s_axi_bvalid = Output(Bool())
    val s_axi_bready = Input(Bool())
    val s_axi_araddr = Input(UInt(32.W))
    val s_axi_arlen = Input(UInt(8.W))
    val s_axi_arsize = Input(UInt(3.W))
    val s_axi_arburst = Input(UInt(2.W))
    val s_axi_arvalid = Input(Bool())
    val s_axi_arready = Output(Bool())
    val s_axi_rdata = Output(UInt(32.W))
    val s_axi_rresp = Output(UInt(2.W))
    val s_axi_rlast = Output(Bool())
    val s_axi_rvalid = Output(Bool())
    val s_axi_rready = Input(Bool())
    val m_irq = Output(Bool())
    val performance = if (exposePerformance) Some(Output(new GpuHostPerformanceCounters)) else None

    val m_axi_awid = Output(UInt(memoryAxiIdWidth.W))
    val m_axi_awaddr = Output(UInt(gpuConfig.xLen.W))
    val m_axi_awlen = Output(UInt(8.W))
    val m_axi_awsize = Output(UInt(3.W))
    val m_axi_awburst = Output(UInt(2.W))
    val m_axi_awlock = Output(Bool())
    val m_axi_awcache = Output(UInt(4.W))
    val m_axi_awprot = Output(UInt(3.W))
    val m_axi_awqos = Output(UInt(4.W))
    val m_axi_awvalid = Output(Bool())
    val m_axi_awready = Input(Bool())
    val m_axi_wdata = Output(UInt(memoryAxiDataWidth.W))
    val m_axi_wstrb = Output(UInt(memoryAxiDataBytes.W))
    val m_axi_wlast = Output(Bool())
    val m_axi_wvalid = Output(Bool())
    val m_axi_wready = Input(Bool())
    val m_axi_bid = Input(UInt(memoryAxiIdWidth.W))
    val m_axi_bresp = Input(UInt(2.W))
    val m_axi_bvalid = Input(Bool())
    val m_axi_bready = Output(Bool())
    val m_axi_arid = Output(UInt(memoryAxiIdWidth.W))
    val m_axi_araddr = Output(UInt(gpuConfig.xLen.W))
    val m_axi_arlen = Output(UInt(8.W))
    val m_axi_arsize = Output(UInt(3.W))
    val m_axi_arburst = Output(UInt(2.W))
    val m_axi_arlock = Output(Bool())
    val m_axi_arcache = Output(UInt(4.W))
    val m_axi_arprot = Output(UInt(3.W))
    val m_axi_arqos = Output(UInt(4.W))
    val m_axi_arvalid = Output(Bool())
    val m_axi_arready = Input(Bool())
    val m_axi_rid = Input(UInt(memoryAxiIdWidth.W))
    val m_axi_rdata = Input(UInt(memoryAxiDataWidth.W))
    val m_axi_rresp = Input(UInt(2.W))
    val m_axi_rlast = Input(Bool())
    val m_axi_rvalid = Input(Bool())
    val m_axi_rready = Output(Bool())
    val jointTessellationGeometryInvalidate =
      if (jointTessellationGeometryNative)
        Some(Flipped(Decoupled(new CacheLineInvalidate(gpuConfig))))
      else None
    val jointTessellationGeometryInvalidateDone =
      if (jointTessellationGeometryNative) Some(Decoupled(new CacheLineInvalidate(gpuConfig))) else None
    val jointPatchReplies = Option.when(exposeJointPatchReplies)(new TessellationPatchReplyTestIO)
  })

  withClockAndReset(io.s_axi_aclk, !io.s_axi_aresetn) {
    val host = Module(
      new GpuHostAxi(
        graphicsConfig,
        shaderConfig,
        fragCore,
        vertCore,
        deviceId = deviceId,
        version = version,
        unifiedCommandMmio = true,
        commandIdWidth = commandIdWidth,
        textureFaultReporting = true,
        computeScalarFpu = enableFpuBackend && gpuConfig.enableFpu,
        graphicsScalarFpu = enableFpuBackend && shaderConfig.enableFpu,
        sharedShader = sharedShader.map(_.copy(shaderPayload = None)),
        protectVmState = true,
        persistentAttachments = persistentAttachments,
        tileStoreCredits = tileStoreCredits,
        useTileSramBlackBoxes = useBlackBoxes,
        externalBinnedRender = externalRender,
        nativeCompletionInfo = nativeBinnedGraphics.nonEmpty,
        nativeVertexInput = typedGraphics.nonEmpty || nativeBinnedGraphics.nonEmpty,
        visibilityQueries = visibilityQueries,
        nativeIndirectDraw = typedGraphics.nonEmpty || nativeBinnedGraphics.nonEmpty,
        nativeUniformResources = typedGraphics.nonEmpty || nativeBinnedGraphics.nonEmpty,
        nativeVertexReuseEntries = typedGraphics
          .map(_.vertex.postTransformEntries)
          .orElse(nativeBinnedGraphics.map(_.vertex.postTransformEntries))
          .getOrElse(0),
        shaderExecutionLimits = nativeExecutionLimits,
        enableIndirectCompute = enableIndirectCompute,
        imageAvailable = imageAvailable,
        storageAvailable = storageAvailable,
        computeUniformAvailable = computeUniformAvailable,
        computeTextureAvailable = computeTextureAvailable,
        atomicCounterAvailable = atomicCounterAvailable,
        computeBufferBoundsAvailable = computeBufferBoundsAvailable,
        imageDimensionsAvailable = imageDimensionsAvailable,
        computeTexelFetchBoundsAvailable = computeTexelFetchBoundsAvailable,
        graphicsTexelFetchBoundsAvailable = graphicsTexelFetchBoundsAvailable,
        graphicsUniformBoundsAvailable = graphicsUniformBoundsAvailable,
        computeResources = Some(opengpu.config.ComputeResourceProfile(gpuConfig, numComputeUnits, memoryAxiDataBytes)),
        primitiveQueries = primitiveQueries,
        transformFeedback = nativeFeedback,
        transformFeedbackSourceWords = 5 + 4 * typedGraphics
          .map(_.vertex.varyings)
          .orElse(nativeBinnedGraphics.map(_.vertex.varyings))
          .getOrElse(16),
        tessellationHost = legacyTessellationNative,
        imageAtomicAvailable = imageAtomicAvailable,
        storageAtomicAvailable = storageAtomicAvailable,
        tessellationDiscovery = legacyTessellationNative && version >= 2,
        jointTessellationHost = jointTessellationNative || jointTessellationGeometryNative,
        jointTessellationProfile = jointTessellationProfile,
        jointTessellationGeometryHost = jointTessellationGeometryNative,
        jointTessellationGeometryProfile = jointTessellationGeometryProfile,
        jointGeometryFeedback = jointGeometryFeedback,
        nativeDescriptorPreflight = nativeBinnedGraphics.exists(_.descriptorPreflight),
        nativeFragmentBuffersAvailable = nativeFragmentBuffers && storageAtomicAvailable,
        nativeVertexBoundsAvailable = nativeBinnedGraphics.exists(_.vertex.input.attributeBounds),
        nativeProtectedSources = nativeProtectedSources,
        nativeGeometryTransport = nativeGeometryTransport,
        nativeSampleTransport = nativeSampleTransport,
        nativeSampleAlphaToCoverage = nativeSampleAlphaToCoverage,
        nativeSampleFragmentInterpolation = nativeBinnedGraphics.exists(_.fragmentInterpolation),
        nativeRasterSampleMask = nativeBinnedGraphics.exists(_.rasterSampleMask),
        nativeFragmentPixelMask = nativeBinnedGraphics.exists(_.fragmentPixelMask),
        nativeRasterCenterCoverage = nativeBinnedGraphics.exists(_.rasterCenterCoverage),
        nativeOrderedDither = nativeBinnedGraphics.exists(_.storage.orderedDither),
        imageFloatExchangeAvailable = imageFloatExchangeAvailable,
        nativeAdvancedDraws = typedGraphics.exists(_.storage.nativeAdvancedDraws) || nativeBinnedGraphics.exists(
          _.storage.nativeAdvancedDraws
        )
      )
    )
    val system = Module(
      new GpuSystem(
        gpuConfig,
        numComputeUnits = numComputeUnits,
        commandIdWidth = commandIdWidth,
        transactionsPerCu = transactionsPerCu,
        useBlackBoxes = useBlackBoxes,
        enableFpuBackend = enableFpuBackend,
        enableUnifiedCommands = true,
        graphicsHostTransactions = graphicsHostTransactions,
        instructionCacheSets = instructionCacheSets,
        instructionCacheWays = instructionCacheWays,
        instructionCacheMissEntries = instructionCacheMissEntries,
        vectorCacheSets = vectorCacheSets,
        vectorCacheWays = vectorCacheWays,
        enableGraphicsKernels = sharedGraphics,
        shaderPayload = localPayload,
        producerPayloadPins = if (localPayload.nonEmpty) {
          if (tessellationNative)
            MemoryNativeBinnedGraphicsPipeline.payloadPins(nativeBinnedGraphics.get) +
              tessellationPayloadPins + hostShaderPins
          else if (nativeBinnedGraphics.nonEmpty)
            MemoryNativeBinnedGraphicsPipeline.payloadPins(nativeBinnedGraphics.get)
          else if (typedGraphics.nonEmpty) 4
          else sharedShader.get.binPayloadPins(binnedRendering.get.tileEngines)
        } else 0,
        drainGraphicsPayloadWork = localPayload.nonEmpty,
        shaderExecutionLimits = nativeExecutionLimits,
        // This product wrapper ties the external FP handoff unready. Its CUs
        // must use their actual local backend even without graphics quotas.
        enableIndirectCompute = enableIndirectCompute,
        nativeExecutionProfile = true,
        imageAvailable = imageAvailable,
        storageAvailable = storageAvailable,
        computeUniformAvailable = computeUniformAvailable,
        computeTextureAvailable = computeTextureAvailable,
        atomicCounterAvailable = atomicCounterAvailable,
        geometryAvailable = tessellationNative || nativeBinnedGraphics.exists(_.nativeGeometry),
        tessellationAvailable = tessellationNative,
        graphicsImageAvailable = nativeFragmentImages,
        fragmentBuffersAvailable = nativeFragmentBuffers,
        imageAtomicAvailable = imageAtomicAvailable,
        storageAtomicAvailable = storageAtomicAvailable,
        evaluationPatchAvailable = jointTessellationNative || jointTessellationGeometryNative,
        tessellationInfoAvailable = jointTessellationNative || jointTessellationGeometryNative,
        checkedComputeTextures = jointGeometryCheckedTextures && computeTextureAvailable,
        fragmentInterpolationAvailable = nativeBinnedGraphics.exists(_.fragmentInterpolation)
      )
    )
    if (nativeExecutionLimits) system.io.graphicsInstructionLimit.get := host.io.shaderInstructionLimit.get
    val binned = binnedRendering.map(m =>
      Module(
        new MemoryTileBinRenderPipeline(
          graphicsConfig,
          gpuConfig,
          commandIdWidth,
          m.tileEngines,
          m.binPageBytes,
          m.binWriteCredits,
          m.binTileSlots,
          m.binRecordCacheEntries,
          m.attachmentStoreCredits,
          fragCore,
          sharedShader,
          useBlackBoxes,
          m.binDirectoryTiles,
          bankedAttachments = m.bankedAttachments
        )
      )
    )
    val typed = typedGraphics.map(n =>
      Module(
        new MemoryNativeTypedGraphicsPipeline(
          gpuConfig,
          n,
          sharedShader.get,
          graphicsConfig,
          commandIdWidth,
          useSramBlackBoxes = useBlackBoxes
        )
      )
    )
    val nativeBinned = nativeBinnedGraphics.map(n =>
      Module(
        new MemoryNativeBinnedGraphicsPipeline(
          gpuConfig,
          n,
          sharedShader.get,
          graphicsConfig,
          commandIdWidth,
          useSramBlackBoxes = useBlackBoxes,
          fragmentImageAvailable = nativeFragmentImages
        )
      )
    )
    val tessellation = if (legacyTessellationNative) {
      val n = nativeBinnedGraphics.get
      Some(
        Module(
          new TessellationNativeThreeDomainJobImage(
            gpuConfig,
            n.vertex,
            n.fragment,
            sharedShader.get,
            n.renderGraphics(graphicsConfig),
            engines = n.engines,
            pageBytes = n.pageBytes,
            writeCredits = n.writeCredits,
            tileSlots = n.tileSlots,
            pagedCapacity = n.pagedCapacity,
            storage = n.storage,
            useSramBlackBoxes = useBlackBoxes,
            payload = localPayload,
            transformFeedback = nativeFeedback,
            fragmentImageAvailable = tessellationFragmentImages,
            sampleShading = tessellationSampleShading,
            tessellationUniforms = tessellationUniforms
          )
        )
      )
    } else None
    val jointTessellation = Option.when(jointTessellationNative) {
      val n = nativeBinnedGraphics.get
      Module(
        new TessellationJointThreeDomainJobImage(
          gpuConfig,
          n.vertex,
          n.fragment,
          sharedShader.get,
          n.renderGraphics(graphicsConfig),
          engines = n.engines,
          pageBytes = n.pageBytes,
          writeCredits = n.writeCredits,
          tileSlots = n.tileSlots,
          pagedCapacity = n.pagedCapacity,
          storage = n.storage,
          useSramBlackBoxes = useBlackBoxes,
          payload = localPayload,
          transformFeedback = nativeFeedback,
          fragmentImageAvailable = tessellationFragmentImages,
          sampleShading = tessellationSampleShading,
          tessellationUniforms = tessellationUniforms,
          evaluationPatchAvailable = true,
          tessellationInfoAvailable = true,
          primitiveIdInput = true,
          enabled = true
        )
      )
    }
    val jointGeometryInterpolation =
      jointTessellationGeometryNative && tessellationSampleShading && nativeBinnedGraphics.exists(
        _.fragmentInterpolation
      )
    val jointGeometryTessellation = Option.when(jointTessellationGeometryNative) {
      val n = nativeBinnedGraphics.get
      TessellationPatchReplyQualification.withPort(io.jointPatchReplies)(
        Module(
          new TessellationJointThreeDomainGeometryJobImage(
            gpuConfig,
            n.vertex,
            n.fragment,
            sharedShader.get,
            n.renderGraphics(graphicsConfig),
            engines = n.engines,
            pageBytes = n.pageBytes,
            writeCredits = n.writeCredits,
            tileSlots = n.tileSlots,
            pagedCapacity = n.pagedCapacity,
            storage = n.storage,
            useSramBlackBoxes = useBlackBoxes,
            payload = localPayload,
            fragmentImageAvailable = tessellationFragmentImages,
            sampleShading = tessellationSampleShading,
            tessellationUniforms = tessellationUniforms,
            primitiveIdInput = true,
            enabled = true,
            geometryMaskControl = jointGeometryMaskControl,
            transformFeedback = jointGeometryFeedback,
            checkedTextures = jointGeometryCheckedTextures,
            groupedTexture = jointGeometryCheckedTextures,
            fragmentInterpolationAvailable = jointGeometryInterpolation
          )
        )
      )
    }
    val tessellationPorts = tessellation
      .map[TessellationHostPhysicalPorts](_.io)
      .orElse(jointTessellation.map(_.io))
      .orElse(jointGeometryTessellation.map(_.io))
    val tessellationMemory =
      if (tessellationNative)
        Some(
          Module(new TessellationHostMemoryFabric(gpuConfig, legacyGraphicsHostTransactions, tessellationTransactions))
        )
      else None
    val tessellationRouter =
      if (tessellationNative)
        Some(
          Module(
            new TessellationHostShaderRouter(
              gpuConfig,
              numComputeUnits,
              commandIdWidth,
              hostShaderTasksPerClient,
              localPayload,
              imageAvailable = nativeFragmentImages,
              fragmentBuffersAvailable = nativeFragmentBuffers,
              legacyGeometry = nativeBinnedGraphics.exists(_.nativeGeometry),
              tessellationImageAvailable = tessellationFragmentImages,
              evaluationPatchAvailable = jointTessellationNative || jointTessellationGeometryNative,
              tessellationInfoAvailable = jointTessellationNative || jointTessellationGeometryNative,
              fragmentInterpolationAvailable = nativeBinnedGraphics.exists(_.fragmentInterpolation),
              tessellationFragmentInterpolationAvailable = jointGeometryInterpolation
            )
          )
        )
      else None
    val tessellationPayload =
      if (tessellationNative) localPayload.map(p => Module(new TessellationHostPayloadOwner(p))) else None
    val queries =
      if (visibilityQueries)
        Some(
          Module(
            new opengpu.graphics.NativeVisibilityQueryEngine(
              gpuConfig,
              contexts = opengpu.graphics.NativeVisibilityQueryCapabilities.activeContexts,
              producers = nativeBinnedGraphics.map(_.engines).getOrElse(1)
            )
          )
        )
      else None
    queries.foreach { q =>
      q.io.command <> host.io.queryCommand.get; host.io.queryReply.get <> q.io.reply
      q.io.satp := host.io.vectorSatp; q.io.cancel := host.io.binCancel.get
    }
    val primitiveCounters =
      if (primitiveQueries)
        Some(
          Module(
            new opengpu.graphics.NativePrimitiveQueryEngine(
              gpuConfig,
              contexts = opengpu.graphics.NativePrimitiveQueryCapabilities.activeContexts
            )
          )
        )
      else None
    primitiveCounters.foreach { q =>
      q.io.command <> host.io.primitiveQueryCommand.get; host.io.primitiveQueryReply.get <> q.io.reply
      q.io.satp := host.io.vectorSatp; q.io.cancel := host.io.binCancel.get
    }
    val feedbackControl =
      if (nativeFeedback) Some(Module(new opengpu.graphics.NativeTransformFeedbackControl(gpuConfig))) else None
    val sharedFeedback =
      tessellationNative && nativeFeedback && (!jointTessellationGeometryNative || jointGeometryFeedback)
    val feedbackTransfer = Option.when(sharedFeedback)(Module(new opengpu.graphics.TransformFeedbackOwnerTransfer()))
    val feedbackAdmission = Option.when(sharedFeedback)(
      Module(new TessellationFeedbackAdmission(commandIdWidth, jointTessellationNative, jointGeometryFeedback))
    )
    feedbackControl.foreach { f =>
      f.io.command <> host.io.feedbackCommand.get; host.io.feedbackReply.get <> f.io.reply
      f.io.satp := host.io.vectorSatp; f.io.cancel := host.io.binCancel.get
    }
    val feedbackDataRequest =
      if (nativeFeedback) Some(Wire(Decoupled(new ComputeMemoryRequest(gpuConfig, 64, 2)))) else None
    val feedbackDataResponse = if (nativeFeedback) Some(Wire(Decoupled(new ComputeMemoryResponse(64, 2)))) else None
    val feedbackDataRoot = WireDefault(0.U(32.W))
    val queryTranslationStall = WireDefault(0.U(3.W)); val queryTranslationMiss = WireDefault(0.U(3.W))
    val queryWalkActive = WireDefault(0.U(3.W))
    val nativeTextureGroupEvent = WireDefault(0.U(5.W))
    val nativeTextureDataEvents = WireDefault(VecInit(Seq.fill(8)(false.B)))
    val nativeTextureWalkEvents = WireDefault(VecInit(Seq.fill(8)(false.B)))
    tessellationPorts.foreach { t =>
      val memory = tessellationMemory.get
      memory.io.tessellationRequest <> t.memoryRequest; t.memoryResponse <> memory.io.tessellationResponse
      t.satp := host.io.vectorSatp
      t.flush := host.io.tlbFlush
      t.cancel := host.io.tessellationCancel.get || io.jointPatchReplies.map(_.cancelGeometry).getOrElse(false.B)
      t.out.foreach(_.ready := true.B)
    }
    jointGeometryTessellation.foreach { t =>
      io.jointTessellationGeometryInvalidate.get <> t.io.geometryInvalidate
      t.io.geometryInvalidateDone <> io.jointTessellationGeometryInvalidateDone.get
    }
    def connectPhysicalGraphics(
        request: DecoupledIO[ComputeMemoryRequest],
        response: DecoupledIO[ComputeMemoryResponse]
    ): Bool =
      tessellationMemory match {
        case None => system.io.graphicsHostRequest <> request; response <> system.io.graphicsHostResponse; true.B
        case Some(memory) =>
          memory.io.hostRequest <> request; response <> memory.io.hostResponse
          system.io.graphicsHostRequest <> memory.io.memoryRequest;
          memory.io.memoryResponse <> system.io.graphicsHostResponse
          memory.io.hostDrained
      }
    // Texture data and page-table reads are already physical. Preserve the
    // enclosing renderer fabric's translated/physical classification first.
    def attachNativeTexture(
        ports: Option[NativeRgba8TextureRendererPorts],
        request: DecoupledIO[ComputeMemoryRequest],
        response: DecoupledIO[ComputeMemoryResponse],
        baseTransactions: Int
    ): Bool = ports match {
      case None =>
        connectPhysicalGraphics(request, response)
      case Some(clients) =>
        val pool = Module(
          new NativeRgba8TexturePool(
            gpuConfig,
            numComputeUnits,
            clients.client.length,
            useBlackBoxes = useBlackBoxes,
            sharedOutstandingRows = 128,
            cusPerCluster = cusPerTextureCluster
          )
        )
        val memory = Module(new NativeRgba8TextureMemoryFabric(gpuConfig, baseTransactions, nativeTextureClusters))
        pool.io.client <> clients.client; pool.io.cuMask := clients.cuMask
        nativeTextureGroupEvent := PopCount(pool.io.client.map(_.request.fire))
        for (n <- 0 until pool.clusters) {
          nativeTextureDataEvents(n) := pool.io.memoryRequest(n).fire
          nativeTextureWalkEvents(n) := pool.io.pageWalk(n).fire
        }
        pool.io.satp := host.io.vectorSatp; pool.io.flush := host.io.tlbFlush
        val geometryCancel =
          if (jointGeometryCheckedTextures)
            host.io.tessellationCancel.get || io.jointPatchReplies.map(_.cancelGeometry).getOrElse(false.B)
          else false.B
        val geometrySubmit =
          if (jointGeometryCheckedTextures) host.io.jointTessellationGeometrySubmit.get.fire else false.B
        pool.io.cancel := host.io.binCancel.get || geometryCancel
        pool.io.invalidate := host.io.binSubmit.get.fire || geometrySubmit
        memory.io.rendererRequest <> request; response <> memory.io.rendererResponse
        memory.io.dataRequest <> pool.io.memoryRequest; pool.io.memoryResponse <> memory.io.dataResponse
        memory.io.pageWalk <> pool.io.pageWalk; pool.io.pageWalkResponse <> memory.io.pageWalkResponse
        val hostDrained = connectPhysicalGraphics(memory.io.memoryRequest, memory.io.memoryResponse)
        !pool.io.busy && memory.io.drained && hostDrained
    }
    def attachNativeMemory(
        ports: Option[NativeRgba8TextureRendererPorts],
        request: DecoupledIO[ComputeMemoryRequest],
        response: DecoupledIO[ComputeMemoryResponse],
        baseTransactions: Int,
        queryBase: Int
    ): Bool = {
      var currentRequest = request; var currentResponse = response
      var drained: Bool = true.B
      val stalls = scala.collection.mutable.ArrayBuffer.empty[Bool]
      val misses = scala.collection.mutable.ArrayBuffer.empty[Bool]
      val walks = scala.collection.mutable.ArrayBuffer.empty[Bool]
      def attachAuxiliary(
          data: DecoupledIO[ComputeMemoryRequest],
          reply: DecoupledIO[ComputeMemoryResponse],
          root: UInt,
          base: Int
      ): Unit = {
        val memory = Module(new NativeVisibilityQueryMemoryFabric(gpuConfig, baseTransactions, base))
        memory.io.renderRequest <> currentRequest; currentResponse <> memory.io.renderResponse
        memory.io.queryRequest <> data; reply <> memory.io.queryResponse
        memory.io.querySatp := root; memory.io.flush := host.io.tlbFlush
        stalls += memory.io.translationStall; misses += memory.io.translationMiss; walks += memory.io.walkActive
        drained = drained && memory.io.drained
        currentRequest = memory.io.memoryRequest; currentResponse = memory.io.memoryResponse
      }
      queries.foreach(q => attachAuxiliary(q.io.memoryRequest, q.io.memoryResponse, q.io.memorySatp, queryBase))
      feedbackControl.foreach { f =>
        attachAuxiliary(feedbackDataRequest.get, feedbackDataResponse.get, feedbackDataRoot, queryBase + 2)
        attachAuxiliary(f.io.memoryRequest, f.io.memoryResponse, f.io.memorySatp, queryBase + 4)
      }
      primitiveCounters.foreach(q =>
        attachAuxiliary(q.io.memoryRequest, q.io.memoryResponse, q.io.memorySatp, queryBase + 6)
      )
      if (stalls.nonEmpty) {
        queryTranslationStall := PopCount(VecInit(stalls.toSeq))
        queryTranslationMiss := PopCount(VecInit(misses.toSeq)); queryWalkActive := PopCount(VecInit(walks.toSeq))
      }
      val textureDrained = attachNativeTexture(ports, currentRequest, currentResponse, baseTransactions)
      drained && textureDrained
    }
    def attachFeedback(port: opengpu.graphics.TransformFeedbackPipelineIO): Unit = {
      val f = feedbackControl.get
      port.command <> f.io.control; f.io.controlReply <> port.commandReply
      port.scope := host.io.renderFeedbackScope.get; port.cancel := f.io.cancelCore
      feedbackDataRequest.get <> port.memoryRequest; port.memoryResponse <> feedbackDataResponse.get
      feedbackDataRoot := port.memorySatp
      primitiveCounters.foreach { q =>
        q.io.written(0).valid := port.recorded.valid
        q.io.written(0).bits.context := port.recorded.bits.context
        q.io.written(0).bits.root := port.recorded.bits.root; q.io.written(0).bits.count := 1.U
      }
    }
    def attachSharedFeedback(
        legacy: opengpu.graphics.TransformFeedbackPipelineIO,
        tess: opengpu.graphics.TransformFeedbackPipelineIO,
        ownersIdle: Bool,
        memoryIdle: Bool
    ): Unit = {
      val f = feedbackControl.get; val transfer = feedbackTransfer.get; val admission = feedbackAdmission.get
      transfer.io.command <> f.io.control; f.io.controlReply <> transfer.io.commandReply
      transfer.io.switch <> admission.io.switch; admission.io.switchReply <> transfer.io.switchReply
      admission.io.selected := transfer.io.selected; admission.io.poisoned := transfer.io.poisoned;
      admission.io.cancel := host.io.binCancel.get
      // The host holds reset until every renderer reports drained. Send one
      // reset pulse to the transfer owner; holding it high would itself keep
      // the feedback-enabled job busy and prevent that host reset completing.
      val resetGate = Module(new TessellationFeedbackResetGate)
      resetGate.io.resetActive := host.io.binCancel.get; resetGate.io.coreRequest := f.io.cancelCore
      transfer.io.cancel := resetGate.io.pulse
      // During global reset the renderer wrappers deliberately stay busy while
      // their feedback reset is asserted. Waiting for whole-renderer idle here
      // would keep that reset asserted forever; only the feedback exporters and
      // their acknowledged memory traffic need drain before releasing it.
      val resetting = transfer.io.ownerCancel.asUInt.orR
      val feedbackIdle = !legacy.busy && !tess.busy && memoryIdle
      transfer.io.ownerIdle := VecInit(Seq.fill(2)(Mux(resetting, feedbackIdle, ownersIdle)))
      val ports = Seq(legacy, tess)
      for ((port, i) <- ports.zipWithIndex) {
        port.command <> transfer.io.ownerCommand(i); transfer.io.ownerReply(i) <> port.commandReply
        port.scope := host.io.renderFeedbackScope.get; port.cancel := transfer.io.ownerCancel(i)
        port.memoryRequest.ready := feedbackDataRequest.get.ready && transfer.io.selected === (i == 1).B
        port.memoryResponse.valid := feedbackDataResponse.get.valid && transfer.io.selected === (i == 1).B
        port.memoryResponse.bits := feedbackDataResponse.get.bits
      }
      feedbackDataRequest.get.valid := Mux(transfer.io.selected, tess.memoryRequest.valid, legacy.memoryRequest.valid)
      feedbackDataRequest.get.bits := Mux(transfer.io.selected, tess.memoryRequest.bits, legacy.memoryRequest.bits)
      feedbackDataResponse.get.ready := Mux(
        transfer.io.selected,
        tess.memoryResponse.ready,
        legacy.memoryResponse.ready
      )
      feedbackDataRoot := Mux(transfer.io.selected, tess.memorySatp, legacy.memorySatp)
      primitiveCounters.foreach { q =>
        assert(!(legacy.recorded.valid && tess.recorded.valid), "one feedback owner may record a primitive")
        q.io.written(0).valid := legacy.recorded.valid || tess.recorded.valid
        q.io.written(0).bits.context := Mux(
          tess.recorded.valid,
          tess.recorded.bits.context,
          legacy.recorded.bits.context
        )
        q.io.written(0).bits.root := Mux(tess.recorded.valid, tess.recorded.bits.root, legacy.recorded.bits.root)
        q.io.written(0).bits.count := 1.U
      }
      when(transfer.io.selected) { assert(!legacy.memoryRequest.valid, "inactive legacy feedback issued a store") }
        .otherwise { assert(!tess.memoryRequest.valid, "inactive tessellation feedback issued a store") }
    }
    if (!externalRender) sharedShader.foreach(_ => system.io.graphicsKernels.get <> host.io.shared.get)

    host.io.s_axi_aclk := io.s_axi_aclk
    host.io.s_axi_aresetn := io.s_axi_aresetn
    host.io.s_axi_awaddr := io.s_axi_awaddr
    host.io.s_axi_awlen := io.s_axi_awlen
    host.io.s_axi_awsize := io.s_axi_awsize
    host.io.s_axi_awburst := io.s_axi_awburst
    host.io.s_axi_awvalid := io.s_axi_awvalid
    io.s_axi_awready := host.io.s_axi_awready
    host.io.s_axi_wdata := io.s_axi_wdata
    host.io.s_axi_wstrb := io.s_axi_wstrb
    host.io.s_axi_wlast := io.s_axi_wlast
    host.io.s_axi_wvalid := io.s_axi_wvalid
    io.s_axi_wready := host.io.s_axi_wready
    io.s_axi_bresp := host.io.s_axi_bresp
    io.s_axi_bvalid := host.io.s_axi_bvalid
    host.io.s_axi_bready := io.s_axi_bready
    host.io.s_axi_araddr := io.s_axi_araddr
    host.io.s_axi_arlen := io.s_axi_arlen
    host.io.s_axi_arsize := io.s_axi_arsize
    host.io.s_axi_arburst := io.s_axi_arburst
    host.io.s_axi_arvalid := io.s_axi_arvalid
    io.s_axi_arready := host.io.s_axi_arready
    io.s_axi_rdata := host.io.s_axi_rdata
    io.s_axi_rresp := host.io.s_axi_rresp
    io.s_axi_rlast := host.io.s_axi_rlast
    io.s_axi_rvalid := host.io.s_axi_rvalid
    host.io.s_axi_rready := io.s_axi_rready
    io.m_irq := host.io.m_irq

    system.io.gpuCommand <> host.io.gpuCommand.get
    host.io.gpuCompletion.get <> system.io.gpuCompletion
    system.io.graphicsDrained := host.io.graphicsDrained && tessellationMemory.map(_.io.drained).getOrElse(true.B) &&
      tessellationRouter.map(_.io.drained).getOrElse(true.B) && tessellationPayload.map(_.io.drained).getOrElse(true.B)
    host.io.vmContextIdle.get := system.io.vmContextIdle
    host.io.graphicsDependencyIdle.foreach(_ := system.io.graphicsDependencyIdle)
    system.io.commandResetActive := host.io.commandResetActive.get
    host.io.commandResetDone.get := system.io.commandResetDone

    system.io.graphicsShaderRequest <> host.io.kernelMemReq
    host.io.kernelMemResp <> system.io.graphicsShaderResponse
    system.io.graphicsShaderL1Invalidate <> host.io.kernelL1Invalidate
    host.io.kernelL1InvalidateDone <>
      system.io.graphicsShaderL1InvalidateDone
    system.io.graphicsShaderAtomicRequest <>
      host.io.kernelGlobalAtomicRequest
    host.io.kernelGlobalAtomicResponse <>
      system.io.graphicsShaderAtomicResponse
    val textureWordAccepted = WireDefault(false.B)
    val textureLineAccepted = WireDefault(false.B)
    val stagingReadEvent = Wire(UInt(16.W)); stagingReadEvent := host.io.performance.stagingReadBytes
    val stagingWriteEvent = Wire(UInt(16.W)); stagingWriteEvent := host.io.performance.stagingWriteBytes
    val translationStalls = WireDefault(VecInit(Seq.fill(4)(0.U(3.W))))
    val translationMisses = WireDefault(VecInit(Seq.fill(4)(0.U(3.W))))
    val translationWalks = WireDefault(VecInit(Seq.fill(4)(0.U(3.W))))
    if (!externalRender) {
      // Staging (kernarg/VB) and fill/blit/strided DMA share the kernel-word
      // port under VECTOR_SATP. Staging and DMA have disjoint ID ranges. Command,
      // framebuffer and texture word clients each keep their own TLB.
      val stagingClient =
        Module(new TranslatedLineClient(gpuConfig, graphicsHostTransactions, preserveCachePolicy = true))
      val dmaClient = Module(new TranslatedLineClient(gpuConfig, graphicsHostTransactions, preserveCachePolicy = true))
      val cbClient = Module(
        new TranslatedWordClient(
          gpuConfig,
          wordPortTransactions,
          graphicsHostTransactions,
          uncached = true,
          preserveCachePolicy = true,
          bufferCommandReads = bufferCommandReads
        )
      )
      // Reset drains admitted renders, whose command reads must keep progressing.
      // Invalidate once at reset entry; idle invalidation clears the final line
      // before another job can be admitted.
      if (bufferCommandReads) {
        val resetWasActive = RegNext(host.io.commandResetActive.get, false.B)
        cbClient.io.invalidateCommandReads.get := host.io.commandReadsIdle ||
          (host.io.commandResetActive.get && !resetWasActive)
      }
      val fbClient = Module(
        new TranslatedWordClient(
          gpuConfig,
          wordPortTransactions,
          graphicsHostTransactions,
          uncached = true,
          preserveCachePolicy = true,
          coalesceWrites = coalesceFramebufferWrites
        )
      )
      val texClient = Module(
        new TranslatedWordClient(
          gpuConfig,
          textureWordTransactions,
          graphicsHostTransactions,
          bufferTextureReads = bufferTextureReads
        )
      )
      if (bufferTextureReads) {
        val resetWasActive = RegNext(host.io.commandResetActive.get, false.B)
        // Revoke reuse at the job boundary or reset entry. Unlike command
        // buffering, the texture buffer still admits drain reads while idle
        // invalidation is held high after a render fault.
        texClient.io.invalidateTextureReads.get := host.io.commandReadsIdle ||
          (host.io.commandResetActive.get && !resetWasActive)
      }
      val stagingSelect =
        host.io.kernelWordMemReq.bits.transactionId < stagingTransactions.U
      stagingClient.io.in.valid :=
        host.io.kernelWordMemReq.valid && stagingSelect
      stagingClient.io.in.bits := host.io.kernelWordMemReq.bits
      dmaClient.io.in.valid :=
        host.io.kernelWordMemReq.valid && !stagingSelect
      dmaClient.io.in.bits := host.io.kernelWordMemReq.bits
      host.io.kernelWordMemReq.ready := Mux(stagingSelect, stagingClient.io.in.ready, dmaClient.io.in.ready)
      cbClient.io.in <> host.io.cbMem.req
      host.io.cbMem.resp <> cbClient.io.out
      fbClient.io.in <> host.io.fbMem.req
      host.io.fbMem.resp <> fbClient.io.out
      texClient.io.in <> host.io.texMem.req
      host.io.texMem.resp <> texClient.io.out
      stagingClient.io.satp := host.io.vectorSatp
      stagingClient.io.flush := host.io.tlbFlush
      dmaClient.io.satp := host.io.vectorSatp
      dmaClient.io.flush := host.io.tlbFlush
      for (client <- Seq(cbClient, fbClient, texClient)) {
        client.io.satp := host.io.vectorSatp
        client.io.flush := host.io.tlbFlush
      }

      val graphicsRequestArbiter =
        Module(new RRArbiter(new ComputeMemoryRequest(gpuConfig, 64, graphicsHostTransactions), 10))
      def attachGraphicsRequest(
          index: Int,
          request: DecoupledIO[ComputeMemoryRequest],
          base: Int
      ): Unit = {
        graphicsRequestArbiter.io.in(index).valid := request.valid
        graphicsRequestArbiter.io.in(index).bits := request.bits
        graphicsRequestArbiter.io.in(index).bits.transactionId :=
          base.U + request.bits.transactionId
        request.ready := graphicsRequestArbiter.io.in(index).ready
      }
      attachGraphicsRequest(0, stagingClient.io.memReq, 0)
      attachGraphicsRequest(1, dmaClient.io.memReq, 0)
      attachGraphicsRequest(2, cbClient.io.memReq, cbBase)
      attachGraphicsRequest(3, fbClient.io.memReq, fbBase)
      attachGraphicsRequest(4, texClient.io.memReq, texBase)
      attachGraphicsRequest(5, stagingClient.io.pageWalk, stagingTlbBase)
      attachGraphicsRequest(6, dmaClient.io.pageWalk, dmaTlbBase)
      attachGraphicsRequest(7, texClient.io.pageWalk, graphicsTlbBase)
      attachGraphicsRequest(8, cbClient.io.pageWalk, cbTlbBase)
      attachGraphicsRequest(9, fbClient.io.pageWalk, fbTlbBase)
      system.io.graphicsHostRequest <> graphicsRequestArbiter.io.out

      val graphicsResponse = system.io.graphicsHostResponse
      val responseId = graphicsResponse.bits.transactionId
      val responseForStaging = responseId < stagingTransactions.U
      val responseForDma = responseId >= stagingTransactions.U &&
        responseId < cbBase.U
      val responseForCb = responseId >= cbBase.U && responseId < fbBase.U
      val responseForFb = responseId >= fbBase.U && responseId < texBase.U
      val responseForTex = responseId >= texBase.U &&
        responseId < stagingTlbBase.U
      val responseForStagingTlb = responseId >= stagingTlbBase.U &&
        responseId < dmaTlbBase.U
      val responseForDmaTlb = responseId >= dmaTlbBase.U &&
        responseId < graphicsTlbBase.U
      val responseForTlb = responseId >= graphicsTlbBase.U &&
        responseId < cbTlbBase.U
      val responseForCbTlb = responseId >= cbTlbBase.U &&
        responseId < fbTlbBase.U
      val responseForFbTlb = responseId >= fbTlbBase.U &&
        responseId < usedGraphicsTransactionsWithTlb.U
      def attachGraphicsResponse(
          response: DecoupledIO[ComputeMemoryResponse],
          select: Bool,
          base: Int
      ): Unit = {
        response.valid := graphicsResponse.valid && select
        response.bits.readData := graphicsResponse.bits.readData
        response.bits.fault := graphicsResponse.bits.fault
        response.bits.transactionId := responseId - base.U
      }
      attachGraphicsResponse(stagingClient.io.memResp, responseForStaging, 0)
      attachGraphicsResponse(dmaClient.io.memResp, responseForDma, 0)
      attachGraphicsResponse(cbClient.io.memResp, responseForCb, cbBase)
      attachGraphicsResponse(fbClient.io.memResp, responseForFb, fbBase)
      attachGraphicsResponse(texClient.io.memResp, responseForTex, texBase)
      // Merge translated staging and DMA completions (including local faults)
      // back onto the shared kernel-word response port.
      val kernelWordRespArb = Module(new RRArbiter(new ComputeMemoryResponse(64, graphicsHostTransactions), 2))
      kernelWordRespArb.io.in(0) <> stagingClient.io.out
      kernelWordRespArb.io.in(1) <> dmaClient.io.out
      host.io.kernelWordMemResp <> kernelWordRespArb.io.out
      host.io.textureFault.get :=
        stagingClient.io.fault || dmaClient.io.fault || cbClient.io.fault ||
          fbClient.io.fault || texClient.io.fault
      if (persistentAttachments) {
        host.io.commandFault.get := cbClient.io.commandResponseFault.getOrElse(cbClient.io.fault)
        host.io.attachmentFault.get := fbClient.io.responseFault
        host.io.tileTextureFault.get := texClient.io.fault
      }
      stagingClient.io.pageWalkResp.valid :=
        graphicsResponse.valid && responseForStagingTlb
      stagingClient.io.pageWalkResp.bits.readData := graphicsResponse.bits.readData
      stagingClient.io.pageWalkResp.bits.fault := graphicsResponse.bits.fault
      stagingClient.io.pageWalkResp.bits.transactionId :=
        responseId - stagingTlbBase.U
      dmaClient.io.pageWalkResp.valid :=
        graphicsResponse.valid && responseForDmaTlb
      dmaClient.io.pageWalkResp.bits.readData := graphicsResponse.bits.readData
      dmaClient.io.pageWalkResp.bits.fault := graphicsResponse.bits.fault
      dmaClient.io.pageWalkResp.bits.transactionId :=
        responseId - dmaTlbBase.U
      texClient.io.pageWalkResp.valid := graphicsResponse.valid && responseForTlb
      texClient.io.pageWalkResp.bits.readData := graphicsResponse.bits.readData
      texClient.io.pageWalkResp.bits.fault := graphicsResponse.bits.fault
      texClient.io.pageWalkResp.bits.transactionId :=
        responseId - graphicsTlbBase.U
      cbClient.io.pageWalkResp.valid :=
        graphicsResponse.valid && responseForCbTlb
      cbClient.io.pageWalkResp.bits.readData := graphicsResponse.bits.readData
      cbClient.io.pageWalkResp.bits.fault := graphicsResponse.bits.fault
      cbClient.io.pageWalkResp.bits.transactionId := responseId - cbTlbBase.U
      fbClient.io.pageWalkResp.valid :=
        graphicsResponse.valid && responseForFbTlb
      fbClient.io.pageWalkResp.bits.readData := graphicsResponse.bits.readData
      fbClient.io.pageWalkResp.bits.fault := graphicsResponse.bits.fault
      fbClient.io.pageWalkResp.bits.transactionId := responseId - fbTlbBase.U
      graphicsResponse.ready := MuxCase(
        false.B,
        Seq(
          responseForStaging -> stagingClient.io.memResp.ready,
          responseForDma -> dmaClient.io.memResp.ready,
          responseForCb -> cbClient.io.memResp.ready,
          responseForFb -> fbClient.io.memResp.ready,
          responseForTex -> texClient.io.memResp.ready,
          responseForStagingTlb -> stagingClient.io.pageWalkResp.ready,
          responseForDmaTlb -> dmaClient.io.pageWalkResp.ready,
          responseForTlb -> texClient.io.pageWalkResp.ready,
          responseForCbTlb -> cbClient.io.pageWalkResp.ready,
          responseForFbTlb -> fbClient.io.pageWalkResp.ready
        )
      )
      when(graphicsResponse.valid) {
        assert(
          responseForStaging || responseForDma || responseForCb ||
            responseForFb || responseForTex || responseForStagingTlb ||
            responseForDmaTlb || responseForTlb || responseForCbTlb ||
            responseForFbTlb,
          "graphics response must target an attached line, word or TLB client"
        )
      }

      textureWordAccepted := texClient.io.in.fire
      textureLineAccepted := texClient.io.memReq.fire
      translationStalls(0) := stagingClient.io.translationStall.asUInt
      translationMisses(0) := stagingClient.io.translationMiss.asUInt
      translationWalks(0) := stagingClient.io.walkActive.asUInt
      for ((client, index) <- Seq(cbClient, fbClient, texClient).zipWithIndex) {
        translationStalls(index + 1) := client.io.translationStall.asUInt
        translationMisses(index + 1) := client.io.translationMiss.asUInt
        translationWalks(index + 1) := client.io.walkActive.asUInt
      }
    } else if (nativeBinnedGraphics.nonEmpty) {
      val n = nativeBinnedGraphics.get; val renderer = nativeBinned.get
      val fabric =
        Module(new NativeBinnedGraphicsMemoryFabric(gpuConfig, n, kernelWordTransactions, stagingTransactions))
      val groupClients = if (jointGeometryCheckedTextures) {
        val legacy = renderer.io.grouped.get
        val tessellation = jointGeometryTessellation.get.io.textureGroups.get
        val groups =
          Wire(new NativeRgba8TextureRendererPorts(numComputeUnits, legacy.client.length + tessellation.client.length))
        for ((port, index) <- (legacy.client.toSeq ++ tessellation.client.toSeq).zipWithIndex)
          groups.client(index) <> port
        groups.cuMask := VecInit(legacy.cuMask.toSeq ++ tessellation.cuMask.toSeq)
        Some(groups)
      } else renderer.io.grouped
      val textureDrained = attachNativeMemory(
        groupClients,
        fabric.io.memoryRequest,
        fabric.io.memoryResponse,
        NativeBinnedGraphicsMemoryFabric.transactions(n),
        MemoryNativeBinnedGraphicsPipeline.transactions(n) + 6
      )
      val routeReady = WireDefault(true.B)
      val payloadRetired = WireDefault(true.B)
      if (tessellationNative) {
        val t = tessellationPorts.get; val router = tessellationRouter.get; val memory = tessellationMemory.get
        router.io.legacy <> renderer.io.shared; router.io.tessellation <> t.shared;
        system.io.graphicsKernels.get <> router.io.pool
        val geometryTexturesDrained = if (jointGeometryCheckedTextures) textureDrained else true.B
        host.io.tessellationDrained.get :=
          !t.busy && memory.io.tessellationDrained && router.io.drained && geometryTexturesDrained &&
            !tessellationPayload.map(_.io.active).getOrElse(false.B) && !feedbackTransfer
              .map(_.io.busy)
              .getOrElse(false.B) &&
            !feedbackAdmission.map(_.io.busy).getOrElse(false.B)
        routeReady := router.io.drained && memory.io.tessellationDrained && geometryTexturesDrained
        val legacy = Wire(Decoupled(new opengpu.graphics.TileJobDescriptorRequest(commandIdWidth)))
        feedbackAdmission match {
          case Some(admission) =>
            admission.io.submit(0) <> host.io.binSubmit.get
            legacy <> admission.io.render(0)
            attachSharedFeedback(
              renderer.io.feedback.get,
              t.feedback.get,
              !renderer.io.busy && !t.busy && fabric.io.drained && textureDrained && routeReady && payloadRetired,
              textureDrained
            )
          case None => legacy <> host.io.binSubmit.get
        }

        // Acquire both the shared job route and the selected renderer on the
        // same edge, then retain the producer until its completion and drain.
        def dispatchTessellation[Q <: Data](next: DecoupledIO[Q], submit: DecoupledIO[Q], completed: Bool): Unit =
          tessellationPayload match {
            case None        => renderer.io.submit <> legacy; submit <> next
            case Some(owner) =>
              owner.io.acquire.valid := (legacy.valid && renderer.io.submit.ready) || (next.valid && submit.ready)
              owner.io.acquire.bits := next.valid
              when(owner.io.acquire.valid) {
                assert(!(legacy.valid && next.valid), "one host command must select one renderer")
              }
              renderer.io.submit.valid := legacy.valid && owner.io.acquire.ready
              renderer.io.submit.bits := legacy.bits
              legacy.ready := renderer.io.submit.ready && owner.io.acquire.ready
              submit.valid := next.valid && owner.io.acquire.ready
              submit.bits := next.bits
              next.ready := submit.ready && owner.io.acquire.ready
              val selected = RegEnable(owner.io.acquire.bits, false.B, owner.io.acquire.fire)
              owner.io.end.valid := owner.io.active && router.io.drained && Mux(
                selected,
                completed && memory.io.tessellationDrained && geometryTexturesDrained,
                renderer.io.completion.valid && textureDrained
              )
              owner.io.end.bits := true.B
              payloadRetired := !owner.io.active
              router.io.clientPayload.get(0) := renderer.io.poolPayload.get
              router.io.clientPayload.get(1) := t.poolPayload.get
              system.io.graphicsPayload.get := router.io.poolPayload.get
              val pins = renderer.io.payloadPins.get.toSeq ++ t.payloadPins.get.toSeq ++ router.io.payloadPins.get.toSeq
              require(pins.size == system.io.payloadProducerPins.get.length)
              for (i <- pins.indices) system.io.payloadProducerPins.get(i) := pins(i)
              val management = system.io.payloadManagement.get
              for (i <- 0 until localPayload.get.owners) {
                val legacyPort = renderer.io.payload.get(i)
                val tessPort = t.payload.get(i)
                owner.io.legacy(i).control <> legacyPort.control
                legacyPort.controlResponse <> owner.io.legacy(i).controlResponse
                owner.io.legacy(i).request <> legacyPort.request
                legacyPort.response <> owner.io.legacy(i).response
                owner.io.tessellation(i).control <> tessPort.control
                tessPort.controlResponse <> owner.io.tessellation(i).controlResponse
                owner.io.tessellation(i).request <> tessPort.request
                tessPort.response <> owner.io.tessellation(i).response
                management.control(i) <> owner.io.pool(i).control
                owner.io.pool(i).controlResponse <> management.controlResponse(i)
                management.request(i) <> owner.io.pool(i).request
                owner.io.pool(i).response <> management.response(i)
                legacyPort.context := host.io.vectorSatp
                legacyPort.cancel := host.io.binCancel.get
                tessPort.context := host.io.vectorSatp
                tessPort.cancel := host.io.tessellationCancel.get
              }
          }

        tessellation.foreach { path =>
          val next = Wire(Decoupled(new opengpu.graphics.TileJobDescriptorRequest(commandIdWidth)))
          feedbackAdmission match {
            case Some(admission) =>
              admission.io.submit(1) <> host.io.tessellationSubmit.get
              next <> admission.io.render(1)
            case None => next <> host.io.tessellationSubmit.get
          }
          dispatchTessellation(next, path.io.submit, path.io.completion.valid)
          val tessCompletion = host.io.tessellationCompletion.get
          val failed = feedbackAdmission.map(_.io.failure(1).valid).getOrElse(false.B)
          tessCompletion.valid := failed || (path.io.completion.valid && routeReady && payloadRetired)
          tessCompletion.bits := 0.U.asTypeOf(tessCompletion.bits)
          tessCompletion.bits.commandId := path.io.completion.bits.commandId
          tessCompletion.bits.status := path.io.completion.bits.status
          tessCompletion.bits.descriptorReadBytes := path.io.completion.bits.descriptorReadBytes(15, 0)
          // Native tessellation does not yet report draw-record bytes independently.
          tessCompletion.bits.appendReadBytes := 0.U
          tessCompletion.bits.acceptedAppends := path.io.completion.bits.completedDraws
          feedbackAdmission.foreach { a =>
            when(failed) { tessCompletion.bits := a.io.failure(1).bits }; a.io.failure(1).ready := tessCompletion.ready
          }
          val tessDetails = WireDefault(path.io.completion.bits.details)
          feedbackAdmission.foreach { a => when(failed) { tessDetails := a.io.failureDetails(1) } }
          host.io.tessellationCompletionDetails.get := tessDetails
          path.io.completion.ready := !failed && tessCompletion.ready && routeReady && payloadRetired
        }

        jointTessellation.foreach { path =>
          val next = Wire(Decoupled(new TessellationJointJobRequest(commandIdWidth)))
          feedbackAdmission match {
            case Some(admission) =>
              admission.io.submit(1).valid := false.B
              admission.io.submit(1).bits := 0.U.asTypeOf(admission.io.submit(1).bits)
              admission.io.render(1).ready := false.B
              admission.io.failure(1).ready := false.B
              admission.io.jointSubmit.get <> host.io.jointTessellationSubmit.get
              next <> admission.io.jointRender.get
            case None => next <> host.io.jointTessellationSubmit.get
          }
          dispatchTessellation(next, path.io.submit, path.io.completion.valid)
          val completion = host.io.jointTessellationCompletion.get
          val failure = feedbackAdmission.flatMap(_.io.jointFailure)
          val failed = failure.map(_.valid).getOrElse(false.B)
          completion.valid := failed || (path.io.completion.valid && routeReady && payloadRetired)
          completion.bits := path.io.completion.bits
          failure.foreach { reply =>
            when(failed) { completion.bits := reply.bits }
            reply.ready := completion.ready
          }
          path.io.completion.ready := !failed && completion.ready && routeReady && payloadRetired
        }

        jointGeometryTessellation.foreach { path =>
          if (!jointTessellationNative) {
            host.io.jointTessellationSubmit.get.ready := false.B
            host.io.jointTessellationCompletion.get.valid := false.B
            host.io.jointTessellationCompletion.get.bits := 0.U.asTypeOf(host.io.jointTessellationCompletion.get.bits)
          }
          val next = Wire(Decoupled(new TessellationJointGeometryJobRequest(commandIdWidth)))
          feedbackAdmission match {
            case Some(admission) =>
              admission.io.submit(1).valid := false.B
              admission.io.submit(1).bits := 0.U.asTypeOf(admission.io.submit(1).bits)
              admission.io.render(1).ready := false.B
              admission.io.failure(1).ready := false.B
              admission.io.geometrySubmit.get <> host.io.jointTessellationGeometrySubmit.get
              next <> admission.io.geometryRender.get
            case None => next <> host.io.jointTessellationGeometrySubmit.get
          }
          dispatchTessellation(next, path.io.submit, path.io.completion.valid)
          val completion = host.io.jointTessellationGeometryCompletion.get
          val failure = feedbackAdmission.flatMap(_.io.geometryFailure)
          val failed = failure.map(_.valid).getOrElse(false.B)
          completion.valid := failed || (path.io.completion.valid && routeReady && payloadRetired)
          completion.bits := path.io.completion.bits
          failure.foreach { reply =>
            when(failed) { completion.bits := reply.bits }
            reply.ready := completion.ready
          }
          path.io.completion.ready := !failed && completion.ready && routeReady && payloadRetired
        }
      } else renderer.io.submit <> host.io.binSubmit.get
      renderer.io.cancel := host.io.binCancel.get
      if (nativeFeedback && !sharedFeedback) attachFeedback(renderer.io.feedback.get)
      for (e <- 0 until n.engines) {
        renderer.io.out(e).ready := true.B; renderer.io.primitiveDone(e).ready := true.B;
        renderer.io.tileDone(e).ready := true.B
      }
      val completion = host.io.binCompletion.get
      val failedLegacy = feedbackAdmission.map(_.io.failure(0).valid).getOrElse(false.B)
      completion.valid := failedLegacy || (renderer.io.completion.valid && textureDrained && routeReady && payloadRetired);
      completion.bits := 0.U.asTypeOf(completion.bits)
      completion.bits.commandId := renderer.io.completion.bits.commandId;
      completion.bits.status := renderer.io.completion.bits.status
      completion.bits.frontendStatus := Mux(
        renderer.io.completion.bits.faultStage === 1.U || renderer.io.completion.bits.faultStage === 2.U,
        renderer.io.completion.bits.status,
        0.U
      )
      completion.bits.descriptorReadBytes := renderer.io.completion.bits.descriptorReadBytes(15, 0)
      completion.bits.appendReadBytes := renderer.io.completion.bits.drawReadBytes
      completion.bits.acceptedAppends := renderer.io.completion.bits.completedDraws
      feedbackAdmission.foreach { a =>
        when(failedLegacy) { completion.bits := a.io.failure(0).bits }; a.io.failure(0).ready := completion.ready
      }
      val legacyDetails = WireDefault(VecInit(NativeBinnedCompletionInfo.words(renderer.io.completion.bits)))
      feedbackAdmission.foreach { a => when(failedLegacy) { legacyDetails := a.io.failureDetails(0) } }
      host.io.binCompletionDetails.get := legacyDetails
      renderer.io.completion.ready := !failedLegacy && completion.ready && textureDrained && routeReady && payloadRetired
      host.io.binCapabilityWords.get := VecInit(
        NativeBinnedGraphicsCapabilities.words(n, numComputeUnits, graphicsConfig).map(_.U(32.W))
      )
      val renderIdle = !renderer.io.busy && !tessellationPorts
        .map(_.busy)
        .getOrElse(false.B) && fabric.io.drained && textureDrained && routeReady && payloadRetired
      val queryFence =
        if (visibilityQueries || primitiveQueries) Some(Module(new TessellationQueryAdmissionFence)) else None
      queryFence.foreach { f =>
        f.io.accepted := host.io.binSubmit.get.fire || host.io.tessellationSubmit.map(_.fire).getOrElse(false.B) ||
          host.io.jointTessellationSubmit.map(_.fire).getOrElse(false.B) ||
          host.io.jointTessellationGeometrySubmit.map(_.fire).getOrElse(false.B)
        f.io.context := host.io.renderQueryContext.orElse(host.io.renderFeedbackScope.map(_.context)).get
        f.io.root := host.io.vectorSatp; f.io.renderIdle := renderIdle
        f.io.admissionBusy := feedbackAdmission.map(_.io.busy).getOrElse(false.B)
        f.io.legacyFault.valid := completion.fire && completion.bits.status =/= 0.U
        f.io.legacyFault.bits := completion.bits.status
        val geometryCompletion = host.io.jointTessellationGeometryCompletion
        val jointCompletion = host.io.jointTessellationCompletion
        val tessCompletion = host.io.tessellationCompletion
        val geometryFault = geometryCompletion.map(c => c.fire && c.bits.base.status =/= 0.U).getOrElse(false.B)
        val jointFault = jointCompletion.map(c => c.fire && c.bits.status =/= 0.U).getOrElse(false.B)
        val tessFault = tessCompletion.map(c => c.fire && c.bits.status =/= 0.U).getOrElse(false.B)
        f.io.tessFault.valid := geometryFault || jointFault || tessFault
        f.io.tessFault.bits := Mux(
          geometryFault,
          geometryCompletion.map(_.bits.base.status).getOrElse(0.U),
          Mux(
            jointFault,
            jointCompletion.map(_.bits.status).getOrElse(0.U),
            tessCompletion.map(_.bits.status).getOrElse(0.U)
          )
        )
      }
      queries.foreach { q =>
        val context = queryFence.get.io.scopeContext; val root = queryFence.get.io.scopeRoot
        for (e <- 0 until n.engines) {
          val tessSample = tessellationPorts.map(_.out(e))
          val tessFire = tessSample.map(_.fire).getOrElse(false.B)
          assert(!(renderer.io.out(e).fire && tessFire), "one query sample producer owns the host")
          q.io.samples(e).valid := renderer.io.out(e).fire || tessFire
          q.io.samples(e).bits.context := context; q.io.samples(e).bits.root := root
          q.io.samples(e).bits.status := Mux(
            tessFire,
            tessSample.map(_.bits.status).getOrElse(0.U),
            renderer.io.out(e).bits.status
          )
          q.io.samples(e).bits.passingSamples := Mux(
            tessFire,
            tessSample.map(_.bits.passingSamples).getOrElse(0.U),
            renderer.io.out(e).bits.passingSamples
          )
        }
        q.io.jobFault := queryFence.get.io.fault
        q.io.renderIdle := queryFence.get.io.queryIdle
      }
      primitiveCounters.foreach { q =>
        q.io.renderIdle := queryFence.get.io.queryIdle
        q.io.jobFault.valid := queryFence.get.io.fault.valid
        q.io.jobFault.bits.context := queryFence.get.io.fault.bits.context
        q.io.jobFault.bits.root := queryFence.get.io.fault.bits.root
        q.io.jobFault.bits.status := queryFence.get.io.fault.bits.status
      }
      host.io.binDrained.get := renderIdle && !queries.map(_.io.busy).getOrElse(false.B) && !feedbackControl
        .map(_.io.busy)
        .getOrElse(false.B) && !primitiveCounters.map(_.io.busy).getOrElse(false.B) &&
        !feedbackTransfer.map(_.io.busy).getOrElse(false.B) && !feedbackAdmission.map(_.io.busy).getOrElse(false.B)
      if (!tessellationNative) renderer.io.shared <> system.io.graphicsKernels.get
      if (!tessellationNative) localPayload.foreach { _ =>
        val management = system.io.payloadManagement.get
        system.io.graphicsPayload.get := renderer.io.poolPayload.get;
        system.io.payloadProducerPins.get := renderer.io.payloadPins.get
        for (owner <- 0 until n.engines + 1) {
          val port = renderer.io.payload.get(owner)
          management.control(owner) <> port.control; port.controlResponse <> management.controlResponse(owner)
          management.request(owner) <> port.request; port.response <> management.response(owner)
          port.context := host.io.vectorSatp; port.cancel := host.io.binCancel.get
        }
      }
      fabric.io.renderRequest <> renderer.io.memoryRequest; renderer.io.memoryResponse <> fabric.io.renderResponse
      fabric.io.dmaRequest <> host.io.kernelWordMemReq; host.io.kernelWordMemResp <> fabric.io.dmaResponse
      fabric.io.satp := host.io.vectorSatp; fabric.io.flush := host.io.tlbFlush
      val request = renderer.io.memoryRequest
      val virtualRenderer = request.bits.transactionId >= MemoryNativeBinnedGraphicsPipeline.renderBase.U &&
        !MemoryNativeBinnedGraphicsPipeline.imageTransfer(request.bits.transactionId, n)
      stagingReadEvent := Mux(
        request.fire && virtualRenderer && !request.bits.isWrite,
        1.U(16.W) << request.bits.sizeLog2,
        0.U
      )
      stagingWriteEvent := Mux(
        request.fire && virtualRenderer && request.bits.isWrite,
        PopCount(request.bits.byteMask),
        0.U
      )
      for (port <- Seq(host.io.cbMem, host.io.fbMem, host.io.texMem)) {
        port.req.ready := false.B; port.resp.valid := false.B; port.resp.bits := 0.U.asTypeOf(port.resp.bits)
        assert(!port.req.valid, "native binned host must not dispatch the legacy word renderer")
      }
      host.io.textureFault.get := false.B
      translationStalls := fabric.io.translationStall; translationMisses := fabric.io.translationMiss;
      translationWalks := fabric.io.walkActive
      if (visibilityQueries || nativeFeedback) {
        translationStalls(2) := queryTranslationStall; translationMisses(2) := queryTranslationMiss;
        translationWalks(2) := queryWalkActive
      }
    } else if (typedGraphics.nonEmpty) {
      val renderer = typed.get
      val fabric = Module(new NativeTypedGraphicsMemoryFabric(gpuConfig, kernelWordTransactions, stagingTransactions))
      val textureDrained = attachNativeMemory(
        renderer.io.grouped,
        fabric.io.memoryRequest,
        fabric.io.memoryResponse,
        NativeTypedGraphicsMemoryFabric.transactions,
        38
      )
      renderer.io.submit <> host.io.binSubmit.get; renderer.io.cancel := host.io.binCancel.get
      if (nativeFeedback) attachFeedback(renderer.io.feedback.get)
      renderer.io.out.ready := true.B
      val completion = host.io.binCompletion.get
      completion.valid := renderer.io.completion.valid && textureDrained;
      completion.bits := 0.U.asTypeOf(completion.bits)
      completion.bits.commandId := renderer.io.completion.bits.commandId;
      completion.bits.status := renderer.io.completion.bits.status
      completion.bits.descriptorReadBytes := renderer.io.completion.bits.descriptorReadBytes(15, 0)
      completion.bits.appendReadBytes := renderer.io.completion.bits.drawReadBytes
      completion.bits.acceptedAppends := renderer.io.completion.bits.completedDraws
      renderer.io.completion.ready := completion.ready && textureDrained
      host.io.binCapabilityWords.get := renderer.io.capabilityWords
      val renderIdle = !renderer.io.busy && fabric.io.drained && textureDrained
      queries.foreach { q =>
        val context = Reg(UInt(32.W)); val root = Reg(UInt(32.W))
        when(renderer.io.submit.fire) { context := host.io.renderQueryContext.get; root := host.io.vectorSatp }
        q.io.samples(0).valid := renderer.io.out.fire
        q.io.samples(0).bits.context := context; q.io.samples(0).bits.root := root
        q.io.samples(0).bits.status := renderer.io.out.bits.status
        q.io.samples(0).bits.passingSamples := renderer.io.out.bits.passingSamples
        q.io.jobFault.valid := renderer.io.completion.fire && renderer.io.completion.bits.status =/= 0.U
        q.io.jobFault.bits.context := context; q.io.jobFault.bits.root := root
        q.io.jobFault.bits.status := renderer.io.completion.bits.status
        q.io.renderIdle := renderIdle
      }
      primitiveCounters.foreach { q =>
        q.io.renderIdle := renderIdle
        q.io.jobFault.valid := renderer.io.completion.fire && renderer.io.completion.bits.status =/= 0.U
        q.io.jobFault.bits.context := host.io.renderFeedbackScope.get.context
        q.io.jobFault.bits.root := host.io.renderFeedbackScope.get.root
        q.io.jobFault.bits.status := renderer.io.completion.bits.status
      }
      host.io.binDrained.get := renderIdle && !queries.map(_.io.busy).getOrElse(false.B) && !feedbackControl
        .map(_.io.busy)
        .getOrElse(false.B) && !primitiveCounters.map(_.io.busy).getOrElse(false.B)
      renderer.io.shared <> system.io.graphicsKernels.get
      localPayload.foreach { _ =>
        val management = system.io.payloadManagement.get
        system.io.graphicsPayload.get := renderer.io.poolPayload.get
        system.io.payloadProducerPins.get := renderer.io.payloadPins.get
        for (owner <- 0 until 2) {
          val port = renderer.io.payload.get(owner)
          management.control(owner) <> port.control; port.controlResponse <> management.controlResponse(owner)
          management.request(owner) <> port.request; port.response <> management.response(owner)
          port.context := host.io.vectorSatp; port.cancel := host.io.binCancel.get
        }
      }
      fabric.io.renderRequest <> renderer.io.memoryRequest; renderer.io.memoryResponse <> fabric.io.renderResponse
      fabric.io.dmaRequest <> host.io.kernelWordMemReq; host.io.kernelWordMemResp <> fabric.io.dmaResponse
      fabric.io.satp := host.io.vectorSatp; fabric.io.flush := host.io.tlbFlush
      val request = renderer.io.memoryRequest
      val staging = request.bits.transactionId >= 16.U && request.bits.transactionId < 24.U
      stagingReadEvent := Mux(request.fire && staging && !request.bits.isWrite, 1.U(16.W) << request.bits.sizeLog2, 0.U)
      stagingWriteEvent := Mux(request.fire && staging && request.bits.isWrite, PopCount(request.bits.byteMask), 0.U)
      for (port <- Seq(host.io.cbMem, host.io.fbMem, host.io.texMem)) {
        port.req.ready := false.B; port.resp.valid := false.B; port.resp.bits := 0.U.asTypeOf(port.resp.bits)
        assert(!port.req.valid, "native typed host must not dispatch the legacy word renderer")
      }
      host.io.textureFault.get := false.B
      translationStalls := fabric.io.translationStall; translationMisses := fabric.io.translationMiss;
      translationWalks := fabric.io.walkActive
      if (visibilityQueries || nativeFeedback) {
        translationStalls(2) := queryTranslationStall; translationMisses(2) := queryTranslationMiss;
        translationWalks(2) := queryWalkActive
      }
    } else {
      val renderer = binned.get
      val mobile = binnedRendering.get
      val fabric = Module(
        new TileBinHostMemoryFabric(
          gpuConfig,
          binnedMemoryIds,
          mobile.tileEngines,
          kernelWordTransactions,
          stagingTransactions,
          fragCore
        )
      )
      renderer.io.submit <> host.io.binSubmit.get
      host.io.binCompletion.get <> renderer.io.completion
      host.io.binCapabilityWords.get := renderer.io.capabilityWords
      renderer.io.cancel := host.io.binCancel.get
      host.io.binDrained.get := !renderer.io.busy && fabric.io.drained
      sharedShader.foreach(_ => renderer.io.shared.get <> system.io.graphicsKernels.get)
      localPayload.foreach { p =>
        val payload = renderer.io.payload.get; val management = system.io.payloadManagement.get
        system.io.graphicsPayload.get := payload.task
        system.io.payloadProducerPins.get := payload.pinsOut
        for (owner <- 0 until p.owners) {
          management.control(owner) <> payload.producer(owner).control
          payload.producer(owner).controlResponse <> management.controlResponse(owner)
          management.request(owner) <> payload.producer(owner).request
          payload.producer(owner).response <> management.response(owner)
        }
      }
      renderer.io.instructionSatp := host.io.instructionSatp
      renderer.io.vectorSatp := host.io.vectorSatp
      renderer.io.instructionTlbFlush := host.io.tlbFlush
      renderer.io.vectorTlbFlush := host.io.tlbFlush
      stagingReadEvent := (0 until mobile.tileEngines)
        .map(e =>
          Mux(
            renderer.io.kernelWordMemReq(e).fire &&
              !renderer.io.kernelWordMemReq(e).bits.isWrite,
            1.U(16.W) << renderer.io.kernelWordMemReq(e).bits.sizeLog2,
            0.U(16.W)
          )
        )
        .reduce(_ +& _)
      stagingWriteEvent := (0 until mobile.tileEngines)
        .map(e =>
          Mux(
            renderer.io.kernelWordMemReq(e).fire &&
              renderer.io.kernelWordMemReq(e).bits.isWrite,
            1.U(16.W) << renderer.io.kernelWordMemReq(e).bits.sizeLog2,
            0.U(16.W)
          )
        )
        .reduce(_ +& _)
      fabric.io.renderRequest <> renderer.io.memoryRequest
      renderer.io.memoryResponse <> fabric.io.renderResponse
      fabric.io.dmaRequest <> host.io.kernelWordMemReq
      host.io.kernelWordMemResp <> fabric.io.dmaResponse
      fabric.io.satp := host.io.vectorSatp; fabric.io.flush := host.io.tlbFlush
      system.io.graphicsHostRequest <> fabric.io.memoryRequest
      fabric.io.memoryResponse <> system.io.graphicsHostResponse
      for (e <- 0 until mobile.tileEngines) {
        fabric.io.stagingRequest(e) <> renderer.io.kernelWordMemReq(e)
        renderer.io.kernelWordMemResp(e) <> fabric.io.stagingResponse(e)
        renderer.io.kernelMemReq(e).ready := false.B
        renderer.io.kernelMemResp(e).valid := false.B
        renderer.io.kernelMemResp(e).bits := 0.U.asTypeOf(renderer.io.kernelMemResp(e).bits)
        renderer.io.kernelGlobalAtomicRequest(e).ready := false.B
        renderer.io.kernelGlobalAtomicResponse(e).valid := false.B
        renderer.io.kernelGlobalAtomicResponse(e).bits := 0.U.asTypeOf(renderer.io.kernelGlobalAtomicResponse(e).bits)
        renderer.io.kernelL1Invalidate(e).valid := false.B
        renderer.io.kernelL1Invalidate(e).bits := 0.U.asTypeOf(renderer.io.kernelL1Invalidate(e).bits)
        renderer.io.kernelL1InvalidateDone(e).ready := true.B
        assert(!renderer.io.kernelMemReq(e).valid && !renderer.io.kernelGlobalAtomicRequest(e).valid)
      }
      for (port <- Seq(host.io.cbMem, host.io.fbMem, host.io.texMem)) {
        port.req.ready := false.B; port.resp.valid := false.B; port.resp.bits := 0.U.asTypeOf(port.resp.bits)
        assert(!port.req.valid, "binned host must not dispatch the legacy word renderer")
      }
      host.io.textureFault.get := false.B
      translationStalls := fabric.io.translationStall
      translationMisses := fabric.io.translationMiss
      translationWalks := fabric.io.walkActive
    }

    val memoryAxi = Module(
      new ComputeMemoryAxiMaster(
        gpuConfig,
        64,
        systemTransactions,
        memoryAxiDataBytes,
        writeIdCount = Some(system.lowerMemoryIds)
      )
    )
    memoryAxi.io.request <> system.io.memoryRequest
    system.io.memoryResponse <> memoryAxi.io.response
    io.m_axi_awid := memoryAxi.io.m_axi_awid
    io.m_axi_awaddr := memoryAxi.io.m_axi_awaddr
    io.m_axi_awlen := memoryAxi.io.m_axi_awlen
    io.m_axi_awsize := memoryAxi.io.m_axi_awsize
    io.m_axi_awburst := memoryAxi.io.m_axi_awburst
    io.m_axi_awlock := memoryAxi.io.m_axi_awlock
    io.m_axi_awcache := memoryAxi.io.m_axi_awcache
    io.m_axi_awprot := memoryAxi.io.m_axi_awprot
    io.m_axi_awqos := memoryAxi.io.m_axi_awqos
    io.m_axi_awvalid := memoryAxi.io.m_axi_awvalid
    memoryAxi.io.m_axi_awready := io.m_axi_awready
    io.m_axi_wdata := memoryAxi.io.m_axi_wdata
    io.m_axi_wstrb := memoryAxi.io.m_axi_wstrb
    io.m_axi_wlast := memoryAxi.io.m_axi_wlast
    io.m_axi_wvalid := memoryAxi.io.m_axi_wvalid
    memoryAxi.io.m_axi_wready := io.m_axi_wready
    memoryAxi.io.m_axi_bid := io.m_axi_bid
    memoryAxi.io.m_axi_bresp := io.m_axi_bresp
    memoryAxi.io.m_axi_bvalid := io.m_axi_bvalid
    io.m_axi_bready := memoryAxi.io.m_axi_bready
    io.m_axi_arid := memoryAxi.io.m_axi_arid
    io.m_axi_araddr := memoryAxi.io.m_axi_araddr
    io.m_axi_arlen := memoryAxi.io.m_axi_arlen
    io.m_axi_arsize := memoryAxi.io.m_axi_arsize
    io.m_axi_arburst := memoryAxi.io.m_axi_arburst
    io.m_axi_arlock := memoryAxi.io.m_axi_arlock
    io.m_axi_arcache := memoryAxi.io.m_axi_arcache
    io.m_axi_arprot := memoryAxi.io.m_axi_arprot
    io.m_axi_arqos := memoryAxi.io.m_axi_arqos
    io.m_axi_arvalid := memoryAxi.io.m_axi_arvalid
    memoryAxi.io.m_axi_arready := io.m_axi_arready
    memoryAxi.io.m_axi_rid := io.m_axi_rid
    memoryAxi.io.m_axi_rdata := io.m_axi_rdata
    memoryAxi.io.m_axi_rresp := io.m_axi_rresp
    memoryAxi.io.m_axi_rlast := io.m_axi_rlast
    memoryAxi.io.m_axi_rvalid := io.m_axi_rvalid
    io.m_axi_rready := memoryAxi.io.m_axi_rready
    system.io.command.valid := false.B
    system.io.command.bits := 0.U.asTypeOf(system.io.command.bits)
    system.io.commandCompletion.ready := true.B
    system.io.copyDescriptor.valid := false.B
    system.io.copyDescriptor.bits :=
      0.U.asTypeOf(system.io.copyDescriptor.bits)
    system.io.copyCompletion.ready := true.B
    system.io.fillDescriptor.valid := false.B
    system.io.fillDescriptor.bits :=
      0.U.asTypeOf(system.io.fillDescriptor.bits)
    system.io.fillCompletion.ready := true.B
    system.io.stridedCopyDescriptor.valid := false.B
    system.io.stridedCopyDescriptor.bits :=
      0.U.asTypeOf(system.io.stridedCopyDescriptor.bits)
    system.io.stridedCopyCompletion.ready := true.B

    io.performance.foreach { perf =>
      def count(value: UInt): UInt = {
        val counter = RegInit(0.U(64.W))
        counter := counter + value
        counter
      }
      perf.system := system.io.performance
      val maxGraphicsLocalX = RegInit(0.U(16.W))
      system.io.graphicsKernels.foreach { port =>
        when(port.launch.fire && port.launch.bits.launch.localSize(0) > maxGraphicsLocalX) {
          maxGraphicsLocalX := port.launch.bits.launch.localSize(0)
        }
      }
      perf.maxGraphicsLocalX := maxGraphicsLocalX
      for (e <- 0 until 4) {
        val engine = binned.filter(_.io.committedSamples.length > e)
        val accepted = engine.map(_.io.acceptedSamples(e)).getOrElse(0.U(3.W))
        val committed = engine.map(_.io.committedSamples(e)).getOrElse(0.U(3.W))
        perf.binAcceptedSamples(e) := count(accepted)
        perf.binCommittedSamples(e) := count(committed)
        perf.binFourSampleCycles(e) := count((committed === 4.U).asUInt)
      }
      perf.nativeTextureGroups := count(nativeTextureGroupEvent)
      for (n <- 0 until 8) {
        perf.nativeTextureDataReads(n) := count(nativeTextureDataEvents(n).asUInt)
        perf.nativeTexturePageWalks(n) := count(nativeTextureWalkEvents(n).asUInt)
      }
      perf.textureWordReads := count(textureWordAccepted.asUInt)
      perf.textureLineReads := count(textureLineAccepted.asUInt)
      perf.omStallCycles := count(host.io.performance.omStall.asUInt)
      perf.omConflictCycles := count(host.io.performance.omConflict.asUInt)
      perf.rasterStallCycles := count(host.io.performance.rasterStall.asUInt)
      val ordinaryFragmentEvents = typed
        .map(_.io.fragmentEvents)
        .orElse(nativeBinned.map(_.io.fragmentEvents))
        .orElse(binned.map(_.io.fragmentEvents))
        .getOrElse(host.io.performance.fragment)
      val fragmentEvents =
        if (tessellationNative)
          Mux(tessellationPorts.get.busy, tessellationPorts.get.fragmentEvents, ordinaryFragmentEvents)
        else ordinaryFragmentEvents
      for (phase <- 0 until 6)
        perf.fragmentPhaseWorkerCycles(phase) := count(fragmentEvents.phaseWorkers(phase))
      perf.stagingOutstandingCycles := count(fragmentEvents.stagingOutstanding)
      perf.stagingBlockedCycles := count(fragmentEvents.stagingBlocked.asUInt)
      perf.fragmentOutputBlockedCycles := count(fragmentEvents.outputBlocked.asUInt)
      perf.fragmentTrace := Cat(
        io.m_axi_arvalid,
        io.m_axi_awvalid,
        io.m_axi_rvalid,
        io.m_axi_bvalid,
        host.io.performance.rasterStall,
        host.io.performance.omStall,
        fragmentEvents.outputBlocked,
        fragmentEvents.stagingBlocked,
        fragmentEvents.stagingOutstanding,
        fragmentEvents.phaseWorkers.asUInt
      )
      perf.stagingReadBytes := count(stagingReadEvent)
      perf.stagingWriteBytes := count(stagingWriteEvent)
      val management = system.io.payloadManagement
      def controlEvent(operation: Int, predicate: opengpu.graphics.ShaderPayloadControlResponse => Bool): UInt =
        management
          .map(m =>
            PopCount(
              VecInit(m.controlResponse.map(r => r.fire && r.bits.operation === operation.U && predicate(r.bits)))
            )
          )
          .getOrElse(0.U)
      perf.payloadAllocations := count(
        controlEvent(opengpu.graphics.ShaderPayloadControl.allocate, r => r.resident && !r.fault)
      )
      perf.payloadSpills := count(
        controlEvent(opengpu.graphics.ShaderPayloadControl.allocate, r => r.spill && !r.fault)
      )
      perf.payloadReleases := count(controlEvent(opengpu.graphics.ShaderPayloadControl.release, r => !r.fault))
      val localReads = management
        .map(m => m.request.map(r => Mux(r.fire && !r.bits.write, PopCount(r.bits.mask), 0.U)).reduce(_ +& _))
        .getOrElse(0.U)
      val localWrites = management
        .map(m => m.request.map(r => Mux(r.fire && r.bits.write, PopCount(r.bits.mask), 0.U)).reduce(_ +& _))
        .getOrElse(0.U)
      perf.payloadStagingReadBytes := count(localReads); perf.payloadStagingWriteBytes := count(localWrites)
      val reserved = management.map(_.reservedBytes).getOrElse(0.U(32.W))
      val peak = RegInit(0.U(32.W)); when(reserved > peak) { peak := reserved }
      perf.payloadReservedBytes := reserved; perf.payloadPeakReservedBytes := peak
      perf.payloadPinsActive := system.io.payloadProducerPins.map(p => PopCount(p.map(_.valid))).getOrElse(0.U)
      perf.payloadReleaseBlocked := management
        .map(m =>
          PopCount(
            m.control.map(c =>
              c.valid &&
                c.bits.operation === opengpu.graphics.ShaderPayloadControl.release.U && !c.ready
            )
          )
        )
        .getOrElse(0.U)
      perf.payloadDataOffers := management.map(m => PopCount(m.request.map(_.valid))).getOrElse(0.U)
      perf.activeComputeUnits := PopCount(system.io.busyComputeUnits)
      nativeBinnedGraphics match {
        case Some(native) =>
          val port = system.io.graphicsKernels.get
          val taskCount = native.engines + 1 // geometry client zero, then fragment clients
          val indexWidth = math.max(1, log2Ceil(taskCount))
          val localSizes = RegInit(VecInit(Seq.fill(taskCount)(0.U(16.W))))
          when(port.launch.fire && port.launch.bits.commandId < taskCount.U) {
            localSizes(port.launch.bits.commandId(indexWidth - 1, 0)) := port.launch.bits.launch.localSize(0)
          }
          val fragmentOwned = (0 until numComputeUnits).map(cu =>
            port.owned(cu) &&
              port.taskIds(cu) > 0.U && port.taskIds(cu) < taskCount.U
          )
          val fragments = PopCount(VecInit(fragmentOwned))
          val fullFragments = PopCount(
            VecInit(
              (0 until numComputeUnits).map(cu =>
                fragmentOwned(cu) && localSizes(
                  port.taskIds(cu)(indexWidth - 1, 0)
                ) === (gpuConfig.lanes * gpuConfig.warps).U
              )
            )
          )
          perf.activeNativeFragmentCUs := fragments
          perf.activeNativeFullFragmentCUs := fullFragments
          val peakWidth = math.max(1, log2Ceil(numComputeUnits + 1))
          val peakFragments = RegInit(0.U(peakWidth.W))
          val peakFullFragments = RegInit(0.U(peakWidth.W))
          when(nativeBinned.get.io.submit.fire) {
            peakFragments := 0.U; peakFullFragments := 0.U
          }.otherwise {
            when(fragments > peakFragments) { peakFragments := fragments }
            when(fullFragments > peakFullFragments) { peakFullFragments := fullFragments }
          }
          perf.peakNativeFragmentCUs := peakFragments
          perf.peakNativeFullFragmentCUs := peakFullFragments
        case None =>
          perf.activeNativeFragmentCUs := 0.U
          perf.activeNativeFullFragmentCUs := 0.U
          perf.peakNativeFragmentCUs := 0.U
          perf.peakNativeFullFragmentCUs := 0.U
      }
      for (slot <- 0 until 4) {
        perf.translationStallCycles(slot) := count(translationStalls(slot))
        perf.translationMisses(slot) := count(translationMisses(slot))
        perf.walkCycles(slot) := count(translationWalks(slot))
      }
      val request = system.io.memoryRequest
      val bytes = 1.U(8.W) << request.bits.sizeLog2
      perf.lowerReadBytes := count(Mux(request.fire && !request.bits.isWrite, bytes, 0.U))
      perf.lowerWriteBytes := count(Mux(request.fire && request.bits.isWrite, bytes, 0.U))
    }
    system.io.clearPerformanceCounters := false.B
    // Remapped executable snapshots may recycle physical lines; drop I-cache
    // contents whenever software shoots down translation.
    system.io.invalidateInstructionCache := host.io.tlbFlush.valid
    system.io.instructionSatp := host.io.instructionSatp
    system.io.vectorSatp := host.io.vectorSatp
    // `TLB_FLUSH` forwards its scope to both CU MMUs and the graphics
    // word/line clients, so an ASID- or VPN-scoped shootdown leaves other
    // entries warm everywhere.
    system.io.vectorTlbFlush := host.io.tlbFlush
    system.io.instructionTlbFlush := host.io.tlbFlush

    for (cu <- 0 until numComputeUnits) {
      system.io.fpu(cu).ready := false.B
      system.io.vector(cu).ready := false.B
      system.io.scalarMemory(cu).ready := false.B
      // Product software has no resumable trap service.  Each CU converts a
      // consumed trap into a failed kernel completion and retires its faulting
      // warp, so accepting the diagnostic event guarantees forward progress.
      system.io.trap(cu).ready := true.B
      system.io.simtBranch(cu).valid := false.B
      system.io.simtBranch(cu).bits :=
        0.U.asTypeOf(system.io.simtBranch(cu).bits)
    }

  }
}
