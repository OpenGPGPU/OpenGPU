package opengpu.graphics

import chisel3._
import circt.stage.ChiselStage
import opengpu.system.OwnerResourceProfile

/** Register both sides of the combinational coverage unit for isolated setup and area measurements. */
class ClipFanCoverageTiming(g: GraphicsConfig) extends Module {
  private val fan = Module(new ClipFanCoverage(g))
  val io = IO(chiselTypeOf(fan.io))
  fan.io.polygon := RegNext(io.polygon)
  fan.io.x := RegNext(io.x)
  fan.io.y := RegNext(io.y)
  fan.io.front := RegNext(io.front)
  fan.io.sampleMode := RegNext(io.sampleMode)
  io.masks := RegNext(fan.io.masks)
}

object EmitClipFanCoverage {
  def main(args: Array[String]): Unit = {
    require(args.length == 1, "expected an RTL output directory")
    val profile = OwnerResourceProfile.boundedResourceJointGeometryStage
    require(profile.native.vertex.clipPolygonCoverage && profile.native.rasterSampleMask)
    ChiselStage.emitSystemVerilogFile(
      new ClipFanCoverageTiming(profile.native.renderGraphics(profile.graphics)),
      Array("--target-dir", args(0)),
      Array("--lowering-options=disallowLocalVariables,disallowPackedArrays")
    )
  }
}
