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
  def manifest(
      rtlEmitted: Boolean,
      inlineAssertions: Boolean = false,
      alphaToCoverage: Boolean = false
  ): String = {
    val p = if (alphaToCoverage) OwnerResourceProfile.sampleCoverageStage else OwnerResourceProfile.sampleStage
    val profileId =
      if (alphaToCoverage) OwnerResourceProfile.sampleCoverageStageId else OwnerResourceProfile.sampleStageId
    val stageName =
      if (alphaToCoverage) OwnerResourceProfile.sampleCoverageStageName else OwnerResourceProfile.sampleStageName
    val render = p.native.renderGraphics(p.graphics)
    val words = p.requiredDiscovery
      .map { case (address, value) =>
        s"""{"address":$address,"value":$value}"""
      }
      .mkString(",")
    val mode = if (inlineAssertions) ",\"assertionMode\":\"inline\"" else ""
    val coverage = if (alphaToCoverage) ",\"nativeSampleAlphaToCoverage\":true" else ""
    s"""{"version":2,"ownerResourceVersion":2,"ownerResourceStage":"$stageName","profile":"$profileId","computeUnits":${p.computeUnits},"frameWidth":${p.graphics.screenWidth},"frameHeight":${p.graphics.screenHeight},"lanes":${p.execution.lanes},"warps":${p.execution.warps},"transactionsPerCu":${p.transactionsPerCu},"axiDataBytes":${p.axiDataBytes},"engines":${p.native.engines},"nativeMaxWidth":${render.screenWidth},"nativeMaxHeight":${render.screenHeight},"pagedCapacity":${p.native.pagedCapacity},"payloadBytes":${p.native.payload.get.capacityBytes},"resourceDiscoveryWords":${p.requiredDiscovery.size},"computeFeatureFlags":${p
        .requiredDiscovery(2)
        ._2},"targetFps":60,"nativeGeometryDraw":${p.native.nativeGeometry},"nativeGeometryTransport":${p.nativeGeometryTransport},"transformFeedback":${p.native.transformFeedback},"nativeSampleShading":${p.native.sampleShading},"nativeSampleTransport":${p.nativeSampleTransport},"nativeFragmentVersions":[6,7],"tessellationFragmentImages":${p.tessellationFragmentImages},"tessellationSampleShading":${p.tessellationSampleShading},"fullResourceQualification":false,"rtlEmitted":$rtlEmitted,"sourceQualificationRequired":true,"gpuExecution":false,"clockQualified":false,"fpsQualified":false,"requiredDiscovery":[$words]$mode$coverage}""" + "\n"
  }
  private[system] def firtoolOptions(inlineAssertions: Boolean): Array[String] =
    Array("--lowering-options=disallowLocalVariables,disallowPackedArrays") ++
      (if (inlineAssertions) Array("--enable-layers=Verification,Verification.Assert") else Array.empty[String])

  def main(args: Array[String]): Unit = {
    val alphaToCoverage = args.contains("--alpha-to-coverage")
    val invocation = args.filterNot(_ == "--alpha-to-coverage")
    require(args.length - invocation.length <= 1, "repeat --alpha-to-coverage is invalid")
    if (invocation.sameElements(Array("--describe"))) {
      print(manifest(rtlEmitted = false, alphaToCoverage = alphaToCoverage))
      return
    }
    require(
      sys.props.get("opengpu.fullHostQualification").contains("1"),
      "complete owner host emission requires explicit full-host qualification"
    )
    require(
      (invocation.length == 2 || (invocation.length == 3 && invocation(2) == "--inline-assertions")) &&
        invocation(0) == "--output",
      "usage: PrepareOwnerResourceSampleHost --output NEW_DIRECTORY [--inline-assertions] [--alpha-to-coverage]"
    )
    val inlineAssertions = invocation.length == 3
    val output = Paths.get(invocation(1)).toAbsolutePath.normalize
    require(!Files.exists(output), "owner host output must be a new directory")
    Files.createDirectories(output)
    val rtl = output.resolve("rtl")
    val p = if (alphaToCoverage) OwnerResourceProfile.sampleCoverageStage else OwnerResourceProfile.sampleStage
    val profileId =
      if (alphaToCoverage) OwnerResourceProfile.sampleCoverageStageId else OwnerResourceProfile.sampleStageId
    ChiselStage.emitSystemVerilogFile(
      new OwnerResourceSampleProductRecipeHost(p),
      Array("--target-dir", rtl.toString),
      firtoolOptions(inlineAssertions)
    )
    Files.writeString(rtl.resolve("NativeFourEngineSramModels.sv"), NativeFourEngineSramModels.source)
    Files.writeString(
      output.resolve("owner-manifest.json"),
      manifest(rtlEmitted = true, inlineAssertions = inlineAssertions, alphaToCoverage = alphaToCoverage)
    )
    println(
      s"OWNER_RESOURCE_HOST_PREPARED profile=$profileId words=${p.requiredDiscovery.size} frame=640x480 clockQualified=false fpsQualified=false"
    )
  }
}
