package opengpu.graphics

import chisel3._
import chisel3.util._

private[graphics] object FragmentAlphaToCoverage {
  def mask(alpha: UInt, sampleCount: UInt): UInt = {
    def thresholds(samples: Int): UInt = {
      val enabled = (0 until samples).map { sample =>
        val threshold = java.lang.Float.floatToRawIntBits((2 * sample + 1).toFloat / (2 * samples))
        alpha >= threshold.U
      }
      VecInit(enabled.padTo(4, false.B)).asUInt
    }

    val invalidAlpha = alpha(31) || (alpha(30, 23) === "hff".U && alpha(22, 0).orR)
    val covered =
      MuxLookup(sampleCount, 0.U(4.W))(Seq(1.U -> thresholds(1), 2.U -> thresholds(2), 4.U -> thresholds(4)))
    Mux(invalidAlpha, 0.U, covered)
  }
}

/** Alpha-to-coverage conversion for 1/2/4 samples.
  *
  * Rounds clamped alpha to the sample count and enables that many low-order samples in a deterministic order,
  * intersecting with incoming coverage. NaN, negative and zero alpha enable nothing; alpha at or above one enables
  * every sample under the active count. The converted coverage feeds a subsequent sample-mask combine. Disabled
  * conversion passes coverage.
  */
object FragmentAlphaToCoverageStatus { val ok = 0; val invalid = 1 }

class FragmentAlphaToCoverageRequest extends Bundle {
  val tag = UInt(8.W); val alpha = UInt(32.W); val coverage = UInt(4.W); val sampleCount = UInt(3.W);
  val enable = Bool()
}
class FragmentAlphaToCoverageResult extends Bundle {
  val tag = UInt(8.W); val status = UInt(2.W); val covered = UInt(3.W); val coverage = UInt(4.W)
}

class FragmentAlphaToCoverageUnit extends Module {
  val io = IO(new Bundle {
    val in = Flipped(Decoupled(new FragmentAlphaToCoverageRequest))
    val out = Decoupled(new FragmentAlphaToCoverageResult)
    val busy = Output(Bool())
  })
  private val phase = RegInit(false.B); private val result = Reg(new FragmentAlphaToCoverageResult)
  io.in.ready := !phase; io.out.valid := phase; io.out.bits := result; io.busy := phase
  private val q = io.in.bits
  private val validCount = q.sampleCount === 1.U || q.sampleCount === 2.U || q.sampleCount === 4.U
  private val lowMask = MuxLookup(q.sampleCount, 0.U(4.W))(Seq(1.U -> 1.U(4.W), 2.U -> 3.U(4.W), 4.U -> 15.U(4.W)))
  private val canonical = (q.coverage >> q.sampleCount) === 0.U
  private val legal = validCount && canonical
  private val converted = q.coverage & FragmentAlphaToCoverage.mask(q.alpha, q.sampleCount)
  private val effective = Mux(q.enable, converted, q.coverage & lowMask)
  when(!phase && io.in.valid) {
    result := 0.U.asTypeOf(result); result.tag := q.tag
    result.status := Mux(legal, FragmentAlphaToCoverageStatus.ok.U, FragmentAlphaToCoverageStatus.invalid.U)
    result.coverage := Mux(legal, effective, 0.U(4.W))
    result.covered := Mux(legal, PopCount(effective), 0.U(3.W))
    phase := true.B
  }.elsewhen(phase && io.out.ready) { phase := false.B }
}
