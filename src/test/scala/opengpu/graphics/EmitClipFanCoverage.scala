package opengpu.graphics

import circt.stage.ChiselStage
import opengpu.system.OwnerResourceProfile

/** Emit the actual coverage queue and edge pipeline used by the joint raster stage. */
object EmitClipFanCoverage {
  def main(args: Array[String]): Unit = {
    require(args.length == 1, "expected an RTL output directory")
    val profile = OwnerResourceProfile.boundedResourceJointGeometryStage
    require(profile.native.vertex.clipPolygonCoverage && profile.native.rasterSampleMask)
    ChiselStage.emitSystemVerilogFile(
      new ClipFanCoverage(profile.native.renderGraphics(profile.graphics), 8),
      Array("--target-dir", args(0)),
      Array("--lowering-options=disallowLocalVariables,disallowPackedArrays")
    )
  }
}
