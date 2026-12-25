package opengpu.graphics

import chisel3._

/** Exact half-plane tests on the 2x2 quad's sample grid, in both edge directions.
  *
  * Translate the endpoints to the first sample before taking their determinant. The difference between a signed 64-bit
  * endpoint and a fixed-point pixel position fits in 65 bits. The remaining samples are at integer multiples of half a
  * pixel along each axis. All sums and differences retain their carry.
  */
private[graphics] class ClipQuadEdge(g: GraphicsConfig) extends RawModule {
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

  private val a = io.from.y -& io.to.y
  private val b = io.to.x -& io.from.x
  private val topLeft = Mux(io.front, a < 0.S || (a === 0.S && b < 0.S), a > 0.S || (a === 0.S && b > 0.S))
  private val ux = io.from.x -& io.origin.x
  private val uy = io.from.y -& io.origin.y
  private val vx = io.to.x -& io.origin.x
  private val vy = io.to.y -& io.origin.y
  // Bias the determinant once for strict positive or inclusive negative tests. Each sample then only needs a sign.
  private val bias = (io.front =/= topLeft).asUInt.zext
  private val base = (ux * vy) -& (vx * uy) -& bias

  private def offsets(coefficient: SInt): Seq[SInt] = {
    val step = coefficient << (g.subPixelBits - 1)
    val pixel = step << 1
    Seq(0.S, step, pixel, pixel +& step)
  }
  private val xs = offsets(a)
  private val ys = offsets(b)
  private val grid = xs.map { x =>
    val column = base +& x
    ys.map { y =>
      val value = column +& y
      io.front =/= value(value.getWidth - 1)
    }
  }
  private val samples = for (lane <- 0 until 4; sample <- 0 until g.maxSampleCount) yield {
    val x = 2 * (lane & 1) + (sample & 1)
    val y = 2 * (lane >> 1) + (sample >> 1)
    if (sample == 1) Mux(io.diagonal, grid(x)(y + 1), grid(x)(y)) else grid(x)(y)
  }
  io.forward := VecInit(samples).asUInt
  // Reversing a nonzero edge flips both the sign and the tie break. A zero-length edge rejects both directions.
  io.reverse := Mux(a === 0.S && b === 0.S, 0.U, ~io.forward)
}

/** Adjacent triangles use opposite directions of the same spoke from vertex zero. */
private[graphics] class ClipFanCoverage(g: GraphicsConfig) extends RawModule {
  val io = IO(new Bundle {
    val polygon = Input(new WindowClipPolygon)
    val x = Input(SInt(g.coordWidth.W))
    val y = Input(SInt(g.coordWidth.W))
    val front = Input(Bool())
    val sampleMode = Input(UInt(2.W))
    val masks = Output(Vec(4, UInt(g.maxSampleCount.W)))
  })

  private val quarter = (BigInt(1) << (g.subPixelBits - 2)).S
  private val origin = Wire(new WindowClipPoint)
  origin.x := (io.x << g.subPixelBits) +& quarter
  origin.y := (io.y << g.subPixelBits) +& quarter
  private def edge(start: Int, end: Int) = {
    val e = Module(new ClipQuadEdge(g))
    e.io.from := io.polygon.points(start)
    e.io.to := io.polygon.points(end)
    e.io.origin := origin
    e.io.front := io.front
    e.io.diagonal := io.sampleMode === 1.U
    e.io
  }
  private val spokes = (1 until PrimitiveClipStage.MaxVertices).map(i => edge(0, i))
  private val parts = (0 until PrimitiveClipStage.MaxVertices - 2).map { i =>
    val rim = edge(i + 1, i + 2)
    Mux(io.polygon.parts(i), spokes(i).forward & rim.forward & spokes(i + 1).reverse, 0.U)
  }
  private val union = parts.reduce(_ | _).asTypeOf(io.masks)
  private val active = VecInit((0 until g.maxSampleCount).map(s => s.U < (1.U << io.sampleMode))).asUInt
  for (lane <- 0 until 4) io.masks(lane) := union(lane) & active
}
