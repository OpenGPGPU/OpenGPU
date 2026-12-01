package opengpu.graphics

import chisel3._
import opengpu.config.GpuConfig
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec

private class GeometryPixelMaskAdmission extends Module {
  private val c = GpuConfig(lanes = 16, warps = 8)
  private val f = FragmentShaderConfig(16, 4)
  val io = IO(new Bundle {
    val draw = Input(new FragmentShaderDraw(f)); val geometryValid = Input(Bool())
    val control = Input(UInt(32.W)); val coverage = Input(UInt(4.W)); val enabled = Input(Bool())
    val admitted = Output(Vec(16, Bool())); val replay = Output(Vec(16, Bool()))
    val sample = Output(Bool()); val geometry = Output(Bool()); val metadataWords = Output(UInt(2.W))
    val invalidControl = Output(Bool()); val mask = Output(UInt(4.W)); val bounds = Output(Bool())
  })
  for (i <- 0 until 16) {
    val (invalid, bounds) = FragmentShaderDescriptor.errors(
      io.draw,
      f,
      GraphicsConfig(),
      c,
      geometryInput = (i & 1) != 0,
      sampleShading = (i & 2) != 0,
      primitiveIdInput = (i & 4) != 0,
      geometryMaskControl = (i & 8) != 0
    )
    io.admitted(i) := !invalid && !bounds
    io.replay(i) := FragmentInputAbi.replaySupported(
      io.draw.version,
      io.geometryValid,
      geometryInput = (i & 1) != 0,
      sampleShading = (i & 2) != 0,
      primitiveIdInput = (i & 4) != 0,
      geometryMaskControl = (i & 8) != 0
    )
    if (i == 15) io.bounds := bounds
  }
  io.sample := FragmentInputAbi.hasSample(io.draw.version)
  io.geometry := FragmentInputAbi.hasGeometry(io.draw.version)
  io.metadataWords := FragmentInputAbi.metadataWords(io.draw.version)
  io.invalidControl := FragmentSampleAbi.invalidControl(io.control, io.draw.version)
  io.mask := FragmentSampleAbi.effectiveMask(io.coverage, io.control, io.draw.version, io.enabled)
}

/** Actual combinational descriptor/control RTL. This is not shader execution, packing through a memory peer or proof of
  * a discovered hardware profile.
  */
class FragmentGeometryPixelMaskAbiSpec extends AnyFlatSpec {
  import WindowRecordTest.zero
  it should "require independent GS mask provenance at pixel rate without changing old layouts" in {
    val totals = Vector(88, 90, 88, 90, 92, 93, 95, 91, 94, 92)
    for (v <- 1 to 10) assert(FragmentShaderConfig(16, 4).prefixBytes(128, 16, 4, v) == totals(v - 1) * 512)
    assert(!FragmentInputAbi.header("GPU_").contains("GEOMETRY_PIXEL_MASK"))
    simulate(new GeometryPixelMaskAdmission) { d =>
      zero(d.io); val q = d.io.draw
      q.shaderPc.poke(0x1000.U); q.varyingSlots.poke(16.U); q.colorSlots.poke(4.U); q.colorMask.poke(15.U)
      q.scratch.base.poke(0x100000.U); q.scratch.allocationBase.poke(0x100000.U)
      q.scratch.limit.poke(0x110000.U); q.scratch.allocationLimit.poke(0x110000.U)
      for (v <- 0 to 11) {
        q.version.poke(v.U)
        d.io.sample.expect(Set(6, 7, 9)(v).B)
        d.io.geometry.expect(Set(5, 7, 10)(v).B)
        d.io.metadataWords.expect((if (Set(5, 7, 10)(v)) 2 else if (Set(8, 9)(v)) 1 else 0).U)
        for (sideband <- Seq(false, true)) {
          d.io.geometryValid.poke(sideband.B)
          for (i <- 0 until 16) {
            val legal = v match {
              case x if x >= 1 && x <= 4 => true
              case 5                     => (i & 1) != 0; case 6 => (i & 2) != 0; case 7 => (i & 3) == 3
              case 8                     => (i & 4) != 0; case 9 => (i & 6) == 6
              case 10                    => (i & 9) == 9; case _ => false
            }
            d.io.admitted(i).expect(legal.B)
            d.io.replay(i).expect((legal && (!Set(5, 7, 10)(v) || sideband)).B)
          }
        }
      }
      q.version.poke(10.U); d.io.geometryValid.poke(true.B)
      q.scratch.limit.poke((0x100000 + 47104 - 1).U); d.io.bounds.expect(true.B)
      q.scratch.limit.poke((0x100000 + 47104).U); d.io.bounds.expect(false.B)
      d.io.admitted(9).expect(true.B); d.io.admitted(3).expect(false.B); d.io.admitted(12).expect(false.B)
      // Every four-bit shader mask is intersected with every real coverage.
      for (mask <- 0 until 16; coverage <- 0 until 16) {
        d.io.control.poke((61 | 64 | (mask << 7)).U); d.io.coverage.poke(coverage.U); d.io.enabled.poke(true.B)
        d.io.invalidControl.expect(false.B); d.io.mask.expect((coverage & mask).U)
        d.io.enabled.poke(false.B); d.io.mask.expect(0.U)
      }
      for (bit <- 0 until 32) { d.io.control.poke((BigInt(1) << bit).U); d.io.invalidControl.expect((bit >= 11).B) }
      // ABI5 retains its old reserved-bit rejection despite the new owner flag.
      q.version.poke(5.U); d.io.control.poke(64.U); d.io.invalidControl.expect(true.B)
    }
  }
}
