package opengpu.graphics

import chisel3._
import chisel3.util._

/** A raster guard plane at ±2^shift W. Standalone homogeneous clipping still exports unbounded point/line XY. For a
  * normalized viewport extent d, 2^shift d / 2 lies in [2^17,2^18). Thus the planes lie beyond any 16-bit framebuffer
  * plus the maximum point/line width even with a signed 16-bit viewport origin. The resulting endpoints also fit the
  * signed raster coordinates and squared-length accumulator at up to ten subpixel bits.
  */
class RasterGuardBand extends Bundle {
  val enabled = Bool()
  val shift = Vec(2, UInt(5.W))
}

object RasterGuardBand {
  def apply(view: Fp32ViewportState, config: Fp32ViewportConfig): RasterGuardBand = {
    val guard = Wire(new RasterGuardBand)
    val normalized = Fp32ViewportState.normalized(view, config)
    def supported(origin: SInt): Bool = origin === origin(15, 0).asSInt.pad(32)
    guard.enabled := (config.subPixelBits <= 10).B && supported(view.x) && supported(view.y) &&
      normalized.extentX.orR && normalized.extentY.orR
    for ((d, i) <- Seq(normalized.extentX, normalized.extentY).zipWithIndex)
      guard.shift(i) := 3.U +& PriorityEncoder(Reverse(d(15, 0)))
    guard
  }

  def scale(value: ClipFloat, shift: UInt): ClipFloat = {
    val scaled = WireDefault(value)
    when(value.significand.orR) { scaled.exponent := value.exponent + shift.zext }
    scaled
  }

  // A finite FP32 coordinate never crosses a plane beyond the maximum finite word.
  def limit(w: UInt, shift: UInt): UInt = {
    val scaled = scale(ClipFloat.fromFp32(w), shift)
    // A left shift by a power of two is exact even for subnormals.
    // No underflow rounding path is needed for the parallel plane tests.
    val biased = (scaled.exponent + 127.S).asUInt
    val normal = Cat(biased(7, 0), scaled.significand(22, 0))
    val sub = (w(22, 0) << shift)(22, 0).pad(31)
    val magnitude = Mux(
      !scaled.significand.orR || scaled.exponent < (-126).S,
      sub,
      Mux(scaled.exponent > 127.S, "h7f7fffff".U(31.W), normal)
    )
    Cat(w(31), magnitude)
  }
}

/** Exact numerator a*x - b*y + c*y - d*x for a line intersection. Even rounding the two differences separately can
  * erase all the visible pixels when a long line crosses a near or far plane. One multiplier produces four 48-bit
  * terms. Accumulate from least to most significant in radix 2^16, then round the magnitude once to the clip format.
  */
private[graphics] class GuardIntersectionNumerator extends Module {
  val io = IO(new Bundle {
    val start = Input(Bool())
    val cancel = Input(Bool())
    val coefficients = Input(Vec(4, new ClipFloat))
    val values = Input(Vec(2, new ClipFloat))
    val result = Valid(new ClipFloat)
    val inexact = Output(Bool())
  })
  private object State extends ChiselEnum {
    val idle, multiply, align, add, collect, normalize, finish = Value
  }
  private val state = RegInit(State.idle)
  private val coefficients = Reg(Vec(4, new ClipFloat))
  private val values = Reg(Vec(2, new ClipFloat))
  private val index = Reg(UInt(2.W))
  private val magnitude = Reg(UInt(48.W))
  private val exponent = Reg(SInt(12.W))
  private val negative = Reg(Vec(4, Bool()))
  private val products = Reg(Vec(4, UInt(64.W)))
  private val starts = Reg(Vec(4, SInt(8.W)))
  private val cursor = Reg(SInt(8.W))
  private val last = Reg(SInt(8.W))
  private val carry = Reg(SInt(4.W))
  private val digit = Reg(SInt(20.W))

  // The final carry determines the sign. Keep the top three digits and
  // sticky bit for both signs so cancellation never requires a rescan.
  private class LeadingDigits extends Bundle {
    val previous = UInt(32.W)
    val sticky = Bool()
    val top = UInt(48.W)
    val below = Bool()
    val position = SInt(8.W)
  }
  private val positive = Reg(new LeadingDigits)
  private val negated = Reg(new LeadingDigits)
  private def append(history: LeadingDigits, bits: UInt): Unit = {
    when(bits.orR) {
      history.top := Cat(bits, history.previous)
      history.below := history.sticky
      history.position := cursor
    }
    history.sticky := history.sticky || history.previous(15, 0).orR
    history.previous := Cat(bits, history.previous(31, 16))
  }
  private val sign = Reg(Bool())
  private val normalized = Reg(UInt(48.W))
  private val sticky = Reg(Bool())
  private val rounded = normalized(47, 24) +& (normalized(23) && (normalized(24) || normalized(22, 0).orR || sticky))
  io.result.valid := state === State.finish && !io.cancel
  io.result.bits := ClipFloat.zero
  when(normalized.orR) {
    io.result.bits.negative := sign
    io.result.bits.exponent := exponent + rounded(24).asUInt.zext
    io.result.bits.significand := Mux(rounded(24), rounded(24, 1), rounded(23, 0))
  }
  io.inexact := normalized(23, 0).orR || sticky

  when(io.cancel) { state := State.idle }.otherwise {
    switch(state) {
      is(State.idle) {
        when(io.start) {
          coefficients := io.coefficients
          values := io.values
          positive := 0.U.asTypeOf(positive)
          negated := 0.U.asTypeOf(negated)
          index := 0.U
          carry := 0.S
          state := State.multiply
        }
      }
      is(State.multiply) {
        val a = coefficients(index)
        val b = values(index.xorR)
        negative(index) := a.negative ^ b.negative ^ index(0)
        magnitude := a.significand * b.significand
        exponent := a.exponent + b.exponent
        state := State.align
      }
      is(State.align) {
        val start = exponent >> 4
        starts(index) := start
        products(index) := magnitude << exponent.asUInt(3, 0)
        when(index === 0.U || start < cursor) { cursor := start }
        // Each shifted product occupies at most four digits. Include a
        // fifth digit for the final signed carry.
        when(index === 0.U || start + 4.S > last) { last := start + 4.S }
        index := index + 1.U
        state := Mux(index === 3.U, State.add, State.multiply)
      }
      is(State.add) {
        val parts = (0 until 4).map { i =>
          val active = cursor >= starts(i)
          val word = Mux(active, products(i)(15, 0), 0.U).zext
          when(active) { products(i) := products(i) >> 16 }
          Mux(negative(i), -word, word)
        }
        digit := ((parts(0) +& parts(1)) +& (parts(2) +& parts(3))) +& carry
        state := State.collect
      }
      is(State.collect) {
        val bits = digit.asUInt(15, 0)
        val borrow = positive.sticky || positive.previous.orR
        append(positive, bits)
        append(negated, ~bits + !borrow)
        carry := digit >> 16
        sign := digit < 0.S
        cursor := cursor + 1.S
        state := Mux(cursor === last, State.normalize, State.add)
      }
      is(State.normalize) {
        val result = Mux(sign, negated, positive)
        val leading = PriorityEncoder(Reverse(result.top))
        normalized := (result.top << leading)(47, 0)
        sticky := result.below
        // Top bit in digit p has weight 2^(16p + 15 - 46).
        exponent := (result.position << 4) - 31.S - leading.zext
        state := State.finish
      }
      is(State.finish) { state := State.idle }
    }
  }
}
