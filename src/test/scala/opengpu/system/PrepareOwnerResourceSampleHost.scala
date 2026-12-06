package opengpu.system

import chisel3._
import circt.stage.ChiselStage
import java.nio.file.{Files, Paths}

/** Complete geometry/compute/feedback/sample source composition; requires fresh qualification. */
private[system] class OwnerResourceSampleProductRecipeHost(profile: NativeAlignmentHostConfig)
    extends NativeAlignmentHostSystemAxi(
      profile,
      useBlackBoxes = true,
      exposePerformance = true
    ) {
  val macroModelsPresent = IO(Output(Bool()))
  withClockAndReset(io.s_axi_aclk, !io.s_axi_aresetn) {
    macroModelsPresent := Module(new NativeFourEngineSramModels).io.present
  }
}

object PrepareOwnerResourceSampleHost {
  private def selection(
      alphaToCoverage: Boolean,
      fragmentInterpolation: Boolean,
      rasterSampleMask: Boolean,
      fragmentPixelMask: Boolean,
      rasterCenterCoverage: Boolean
  ): (NativeAlignmentHostConfig, String, String) =
    if (rasterCenterCoverage)
      (
        OwnerResourceProfile.sampleCenterCoverageStage,
        OwnerResourceProfile.sampleCenterCoverageStageId,
        OwnerResourceProfile.sampleCenterCoverageStageName
      )
    else if (fragmentPixelMask)
      (
        OwnerResourceProfile.samplePixelMaskStage,
        OwnerResourceProfile.samplePixelMaskStageId,
        OwnerResourceProfile.samplePixelMaskStageName
      )
    else if (rasterSampleMask)
      (
        OwnerResourceProfile.sampleRasterMaskStage,
        OwnerResourceProfile.sampleRasterMaskStageId,
        OwnerResourceProfile.sampleRasterMaskStageName
      )
    else if (fragmentInterpolation)
      (
        OwnerResourceProfile.sampleInterpolationStage,
        OwnerResourceProfile.sampleInterpolationStageId,
        OwnerResourceProfile.sampleInterpolationStageName
      )
    else if (alphaToCoverage)
      (
        OwnerResourceProfile.sampleCoverageStage,
        OwnerResourceProfile.sampleCoverageStageId,
        OwnerResourceProfile.sampleCoverageStageName
      )
    else (OwnerResourceProfile.sampleStage, OwnerResourceProfile.sampleStageId, OwnerResourceProfile.sampleStageName)

  def manifest(
      rtlEmitted: Boolean,
      inlineAssertions: Boolean = false,
      alphaToCoverage: Boolean = false,
      fragmentInterpolation: Boolean = false,
      rasterSampleMask: Boolean = false,
      fragmentPixelMask: Boolean = false,
      rasterCenterCoverage: Boolean = false
  ): String = {
    val (p, profileId, stageName) =
      selection(alphaToCoverage, fragmentInterpolation, rasterSampleMask, fragmentPixelMask, rasterCenterCoverage)
    val render = p.native.renderGraphics(p.graphics)
    val words = p.requiredDiscovery
      .map { case (address, value) =>
        s"""{"address":$address,"value":$value}"""
      }
      .mkString(",")
    val mode = if (inlineAssertions) ",\"assertionMode\":\"inline\"" else ""
    val coverage = if (p.nativeSampleAlphaToCoverage) ",\"nativeSampleAlphaToCoverage\":true" else ""
    val interpolation = if (p.native.fragmentInterpolation) ",\"nativeFragmentInterpolation\":true" else ""
    val mask = if (p.native.rasterSampleMask) ",\"nativeRasterSampleMask\":true" else ""
    val pixelMask = if (p.native.fragmentPixelMask) ",\"nativeFragmentPixelMask\":true" else ""
    val center = if (p.native.rasterCenterCoverage) ",\"nativeRasterCenterCoverage\":true" else ""
    val fragmentVersions = if (p.native.fragmentPixelMask) "6,7,8" else "6,7"
    s"""{"version":2,"ownerResourceVersion":2,"ownerResourceStage":"$stageName","profile":"$profileId","computeUnits":${p.computeUnits},"frameWidth":${p.graphics.screenWidth},"frameHeight":${p.graphics.screenHeight},"lanes":${p.execution.lanes},"warps":${p.execution.warps},"transactionsPerCu":${p.transactionsPerCu},"axiDataBytes":${p.axiDataBytes},"engines":${p.native.engines},"nativeMaxWidth":${render.screenWidth},"nativeMaxHeight":${render.screenHeight},"pagedCapacity":${p.native.pagedCapacity},"payloadBytes":${p.native.payload.get.capacityBytes},"resourceDiscoveryWords":${p.requiredDiscovery.size},"computeFeatureFlags":${p
        .requiredDiscovery(2)
        ._2},"targetFps":60,"nativeGeometryDraw":${p.native.nativeGeometry},"nativeGeometryTransport":${p.nativeGeometryTransport},"transformFeedback":${p.native.transformFeedback},"nativeSampleShading":${p.native.sampleShading},"nativeSampleTransport":${p.nativeSampleTransport},"nativeFragmentVersions":[$fragmentVersions],"tessellationFragmentImages":${p.tessellationFragmentImages},"tessellationSampleShading":${p.tessellationSampleShading},"fullResourceQualification":false,"rtlEmitted":$rtlEmitted,"sourceQualificationRequired":true,"gpuExecution":false,"clockQualified":false,"fpsQualified":false,"requiredDiscovery":[$words]$mode$coverage$interpolation$mask$pixelMask$center}""" + "\n"
  }
  private[system] def firtoolOptions(inlineAssertions: Boolean): Array[String] =
    Array("--lowering-options=disallowLocalVariables,disallowPackedArrays") ++
      (if (inlineAssertions) Array("--enable-layers=Verification,Verification.Assert") else Array.empty[String])

  private def checkInterpolationConnections(profile: NativeAlignmentHostConfig): Unit = {
    val elaborated = ChiselStage.elaborate(new OwnerResourceSampleProductRecipeHost(profile))
    val required = Set(
      "NativeBinnedGraphicsJobReader",
      "TypedFragmentStateReader",
      "FragmentInterpolationBatch",
      "GeometryFragmentShaderRouter",
      "TessellationHostShaderRouter",
      "FragmentInterpolationVectorAccess"
    )
    val parts = elaborated.lazilySerialize.iterator
    var found = Set.empty[String]
    while (found != required && parts.hasNext) {
      val part = parts.next()
      found ++= required.filter(part.contains)
    }
    require(found == required, s"missing interpolation modules ${required -- found}")
    val sampleVersion =
      if (profile.native.rasterCenterCoverage) 6
      else if (profile.native.fragmentPixelMask) 5
      else if (profile.native.rasterSampleMask) 4
      else 3
    println(s"GSS${sampleVersion}_LAYERED_HOST_CONNECTIONS_PASS frame=640x480 cu=2 capacity=128 gpuExecution=false")
  }

  def main(args: Array[String]): Unit = {
    val alphaToCoverage = args.contains("--alpha-to-coverage")
    val fragmentInterpolation = args.contains("--fragment-interpolation")
    val rasterSampleMask = args.contains("--raster-sample-mask")
    val fragmentPixelMask = args.contains("--fragment-pixel-mask")
    val rasterCenterCoverage = args.contains("--raster-center-coverage")
    val features =
      Set(
        "--alpha-to-coverage",
        "--fragment-interpolation",
        "--raster-sample-mask",
        "--fragment-pixel-mask",
        "--raster-center-coverage"
      )
    val invocation = args.filterNot(features)
    require(args.count(features) <= 1, "select at most one exact sample profile")
    if (invocation.sameElements(Array("--describe"))) {
      print(
        manifest(
          rtlEmitted = false,
          alphaToCoverage = alphaToCoverage,
          fragmentInterpolation = fragmentInterpolation,
          rasterSampleMask = rasterSampleMask,
          fragmentPixelMask = fragmentPixelMask,
          rasterCenterCoverage = rasterCenterCoverage
        )
      )
      return
    }
    require(
      sys.props.get("opengpu.fullHostQualification").contains("1"),
      "complete owner host emission requires explicit full-host qualification"
    )
    if (invocation.sameElements(Array("--check-connections"))) {
      require(
        fragmentInterpolation || rasterSampleMask || fragmentPixelMask || rasterCenterCoverage,
        "--check-connections requires an interpolation-capable profile"
      )
      checkInterpolationConnections(
        selection(alphaToCoverage, fragmentInterpolation, rasterSampleMask, fragmentPixelMask, rasterCenterCoverage)._1
      )
      return
    }
    require(
      (invocation.length == 2 || (invocation.length == 3 && invocation(2) == "--inline-assertions")) &&
        invocation(0) == "--output",
      "usage: PrepareOwnerResourceSampleHost --output NEW_DIRECTORY [--inline-assertions] [--alpha-to-coverage | --fragment-interpolation | --raster-sample-mask | --fragment-pixel-mask | --raster-center-coverage]"
    )
    val inlineAssertions = invocation.length == 3
    val output = Paths.get(invocation(1)).toAbsolutePath.normalize
    require(!Files.exists(output), "owner host output must be a new directory")
    Files.createDirectories(output)
    val rtl = output.resolve("rtl")
    val (p, profileId, _) =
      selection(alphaToCoverage, fragmentInterpolation, rasterSampleMask, fragmentPixelMask, rasterCenterCoverage)
    ChiselStage.emitSystemVerilogFile(
      new OwnerResourceSampleProductRecipeHost(p),
      Array("--target-dir", rtl.toString),
      firtoolOptions(inlineAssertions)
    )
    Files.writeString(rtl.resolve("NativeFourEngineSramModels.sv"), NativeFourEngineSramModels.source)
    Files.writeString(
      output.resolve("owner-manifest.json"),
      manifest(
        rtlEmitted = true,
        inlineAssertions = inlineAssertions,
        alphaToCoverage = alphaToCoverage,
        fragmentInterpolation = fragmentInterpolation,
        rasterSampleMask = rasterSampleMask,
        fragmentPixelMask = fragmentPixelMask,
        rasterCenterCoverage = rasterCenterCoverage
      )
    )
    println(
      s"OWNER_RESOURCE_HOST_PREPARED profile=$profileId words=${p.requiredDiscovery.size} frame=640x480 clockQualified=false fpsQualified=false"
    )
  }
}
