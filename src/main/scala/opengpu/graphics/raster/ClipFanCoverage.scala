package opengpu.graphics

import chisel3._
import chisel3.util._

/** One directed edge per cycle. The signed 65-bit differences retain every endpoint bit. The determinant, bias and all
  * half-pixel offsets together fit in 132 signed bits.
  */
private[graphics] class ClipQuadEdge(g: GraphicsConfig) extends Module {
  require(g.subPixelBits >= 2 && g.subPixelBits <= 16)
  val io = IO(new Bundle {
    val from = Input(new WindowClipPoint)
    val to = Input(new WindowClipPoint)
    val origin = Input(new WindowClipPoint)
    val front = Input(Bool())
    val diagonal = Input(Bool())
    val forward = Output(UInt((4 * g.maxSampleCount).W))
    val reverse = Output(UInt((4 * g.maxSampleCount).W))
  })

  private val width = 132
  private val from = RegNext(io.from)
  private val to = RegNext(io.to)
  private val origin = RegNext(io.origin)
  private val front = ShiftRegister(io.front, 2)
  private def difference(x: SInt, y: SInt): SInt = {
    val value = Reg(SInt(65.W))
    value := x -& y
    value
  }
  private val a = difference(from.y, to.y)
  private val b = difference(to.x, from.x)
  private val ux = difference(from.x, origin.x)
  private val uy = difference(from.y, origin.y)
  private val vx = difference(to.x, origin.x)
  private val vy = difference(to.y, origin.y)
  private val topLeft = Mux(front, a < 0.S || (a === 0.S && b < 0.S), a > 0.S || (a === 0.S && b > 0.S))
  private val bias = front =/= topLeft

  // Flipping the sign bit of an n-bit signed product encodes p + 2^(n-1).
  // Flipping all lower bits encodes -p + 2^(n-1) - 1. Subtract those fixed
  // offsets once instead of driving long sign extensions from individual flops.
  private def partials(x: SInt, y: SInt, subtract: Boolean): Seq[(UInt, BigInt)] = {
    require(x.getWidth == 65 && y.getWidth == 65)
    def digit(word: SInt, i: Int): SInt = {
      val bits = word(i * 13 + 12, i * 13)
      if (i == 4) bits.asSInt else bits.zext
    }
    for (i <- 0 until 5; j <- 0 until 5) yield {
      val product = digit(x, i) * digit(y, j)
      val sign = BigInt(1) << (product.getWidth - 1)
      val offset = if (subtract) sign - 1 else sign
      val shift = 13 * (i + j)
      val encoded = RegNext(product.asUInt ^ offset.U(product.getWidth.W))
      ((encoded << shift).pad(width), offset << shift)
    }
  }

  private val terms = partials(ux, vy, subtract = false) ++ partials(vx, uy, subtract = true)
  // Each axis adds up to three half-pixel steps. Both encoded offsets have
  // the same sign weight, even at the first sample where the step count is zero.
  private val offsetWidth = 66 + g.subPixelBits
  private val sampleBias = BigInt(1) << (offsetWidth - 1)
  private val adjustment = -(terms.map(_._2).sum + 2 * sampleBias)
  private val correction = RegNext(adjustment.S(width.W).asUInt - bias.asUInt)
  private def reduce(rows: Seq[UInt], levels: Int): (UInt, Int) = {
    if (rows.size == 2) (RegNext(rows.head + rows.last), levels / 3)
    else {
      val next = rows
        .grouped(3)
        .flatMap {
          case Seq(x, y, z) =>
            val carry = (x & y) | (x & z) | (y & z)
            Seq(x ^ y ^ z, (carry << 1)(width - 1, 0))
          case remaining => remaining
        }
        .toVector
      reduce(if (levels % 3 == 2) next.map(x => RegNext(x)) else next, levels + 1)
    }
  }
  private val (base, cuts) = reduce(terms.map(_._1) :+ correction, 0)

  // The offset registers align with the final carry-propagating sum.
  private def offsets(coefficient: SInt): Seq[UInt] = {
    val step = ShiftRegister(coefficient, 1 + cuts) << (g.subPixelBits - 1)
    val pixel = step << 1
    Seq(0.S, step, pixel, pixel +& step).map(x => RegNext(x.pad(offsetWidth).asUInt ^ sampleBias.U))
  }
  private val xs = offsets(a)
  private val ys = offsets(b).map(y => RegNext(y))
  private val grid = xs.map { x =>
    val column = RegNext(base + x)
    ys.map(y => RegNext((column + y)(width - 1)))
  }
  // Two input stages, small products, compressor cuts, base, columns and sample signs.
  val latency: Int = 6 + cuts
  private val facing = ShiftRegister(front, latency - 2)
  private val diagonal = ShiftRegister(io.diagonal, latency)
  private val degenerate = ShiftRegister(a === 0.S && b === 0.S, latency - 2)
  private val samples = for (lane <- 0 until 4; sample <- 0 until g.maxSampleCount) yield {
    val x = 2 * (lane & 1) + (sample & 1)
    val y = 2 * (lane >> 1) + (sample >> 1)
    val negative = if (sample == 1) Mux(diagonal, grid(x)(y + 1), grid(x)(y)) else grid(x)(y)
    facing =/= negative
  }
  io.forward := VecInit(samples).asUInt
  // Reversing a nonzero edge flips both the sign and the tie break.
  io.reverse := Mux(degenerate, 0.U, ~io.forward)
}

/** Polygon and sample state belong to one primitive and remain stable until all quads retire. Visit the initial spoke,
  * then each rim and its closing spoke. Consecutive triangles share the latter in opposite directions. A result slot is
  * reserved on admission.
  */
private[graphics] class ClipFanCoverage(g: GraphicsConfig, contexts: Int) extends Module {
  val io = IO(new Bundle {
    val polygon = Input(new WindowClipPolygon)
    val front = Input(Bool())
    val sampleMode = Input(UInt(2.W))
    val in = Flipped(Decoupled(new Bundle {
      val x = SInt(g.coordWidth.W)
      val y = SInt(g.coordWidth.W)
    }))
    val out = Decoupled(Vec(4, UInt(g.maxSampleCount.W)))
  })

  private val pending = Module(new Queue(chiselTypeOf(io.in.bits), contexts))
  private val masks = Module(new Queue(chiselTypeOf(io.out.bits), contexts))
  private val owned = RegInit(0.U(log2Ceil(contexts + 1).W))
  io.in.ready := owned < contexts.U
  pending.io.enq.valid := io.in.fire
  pending.io.enq.bits := io.in.bits
  io.out <> masks.io.deq
  when(io.in.fire =/= io.out.fire) { owned := Mux(io.in.fire, owned + 1.U, owned - 1.U) }
  when(io.in.fire) { assert(pending.io.enq.ready) }
  when(io.out.fire) { assert(owned =/= 0.U) }

  private val parts = io.polygon.parts
  private val edges = Seq((0, 1)) ++ (0 until parts.getWidth).flatMap(i => Seq((i + 1, i + 2), (0, i + 2)))
  private val index = RegInit(0.U(log2Ceil(edges.length).W))
  private val visit = pending.io.deq.valid
  private val first = index === 0.U
  private val spoke = !index(0)
  private val last = spoke && !(parts >> (index >> 1)).orR
  private val include = VecInit(edges.indices.map(i => if (i > 0 && i % 2 == 0) parts(i / 2 - 1) else false.B))(index)
  pending.io.deq.ready := last
  when(visit) { index := Mux(last, 0.U, index + 1.U) }

  private val edge = Module(new ClipQuadEdge(g))
  private val points = io.polygon.points
  edge.io.from := VecInit(edges.map(pair => points(pair._1)))(index)
  edge.io.to := VecInit(edges.map(pair => points(pair._2)))(index)
  private val quarter = (BigInt(1) << (g.subPixelBits - 2)).S
  edge.io.origin.x := (pending.io.deq.bits.x << g.subPixelBits) +& quarter
  edge.io.origin.y := (pending.io.deq.bits.y << g.subPixelBits) +& quarter
  edge.io.front := io.front
  edge.io.diagonal := io.sampleMode === 1.U

  private val valid = ShiftRegister(visit, edge.latency, false.B, true.B)
  private val closing = ShiftRegister(spoke, edge.latency)
  private val previous = Reg(chiselTypeOf(edge.io.forward))
  private val rim = Reg(chiselTypeOf(edge.io.forward))
  private val union = Reg(chiselTypeOf(edge.io.forward))
  private val triangle = previous & rim & edge.io.reverse
  private val add = Mux(ShiftRegister(include, edge.latency), triangle, 0.U)
  private val next = Mux(ShiftRegister(first, edge.latency), 0.U, union | add)
  when(valid && closing) { previous := edge.io.forward; union := next }
  when(valid && !closing) { rim := edge.io.forward }
  private val active = VecInit((0 until g.maxSampleCount).map(s => s.U < (1.U << io.sampleMode))).asUInt
  masks.io.enq.valid := valid && ShiftRegister(last, edge.latency)
  masks.io.enq.bits := (next & Fill(4, active)).asTypeOf(io.out.bits)
  when(masks.io.enq.valid) { assert(masks.io.enq.ready, "fan result lost its reserved slot") }
}
