package opengpu.graphics

import chisel3._
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec

import scala.util.Random

class ClipFanCoverageSpec extends AnyFlatSpec {
  private case class Point(x: BigInt, y: BigInt)
  private val vertices = PrimitiveClipStage.MaxVertices
  private val allParts = (1 << (vertices - 2)) - 1

  // Evaluate all three directed edges of each selected triangle independently at each sample.
  private def reference(
      points: Vector[Point],
      parts: Int,
      front: Boolean,
      x: Int,
      y: Int,
      mode: Int,
      bits: Int
  ): Int = {
    val unit = BigInt(1) << bits
    def covers(sample: Int): Boolean = {
      val sx = x * unit + (if ((sample & 1) == 0) 1 else 3) * (unit >> 2)
      val sy = y * unit + (if (sample >= 2 || (mode == 1 && sample == 1)) 3 else 1) * (unit >> 2)
      def inside(u: Point, v: Point): Boolean = {
        val a = u.y - v.y
        val b = v.x - u.x
        val value = a * sx + b * sy + u.x * v.y - u.y * v.x
        val tie = if (a == 0) b.signum else a.signum
        if (front) value > 0 || (value == 0 && tie < 0) else value < 0 || (value == 0 && tie > 0)
      }
      (0 until vertices - 2).exists { i =>
        val p = points.head
        val q = points(i + 1)
        val r = points(i + 2)
        (parts & (1 << i)) != 0 && inside(p, q) && inside(q, r) && inside(r, p)
      }
    }
    (0 until (1 << mode)).filter(covers).map(s => 1 << s).sum
  }

  for ((bits, samples) <- Seq((2, 1), (16, 2), (8, 4))) {
    it should s"preserve signed fan coverage with $bits subpixel bits and up to $samples samples" in {
      val g = GraphicsConfig(screenWidth = 8, screenHeight = 8, subPixelBits = bits, maxSampleCount = samples)
      simulate(new ClipFanCoverage(g)) { dut =>
        val rng = new Random(0xc11f + bits)
        val quarter = BigInt(1) << (bits - 2)
        val lo = BigInt(Long.MinValue)
        val hi = BigInt(Long.MaxValue)
        def q(x: Int, y: Int) = Point(quarter * x, quarter * y)
        val square = Vector(q(1, 1), q(7, 1), q(7, 7), q(1, 7))
        val wide = Vector(Point(lo, lo), Point(hi, lo), Point(hi, hi), Point(lo, hi))
        def check(verticesIn: Vector[Point], parts: Int, x: Int, y: Int): Unit = {
          val points = verticesIn.padTo(vertices, verticesIn.head)
          dut.io.x.poke(x.S)
          dut.io.y.poke(y.S)
          dut.io.polygon.parts.poke(parts.U)
          dut.io.polygon.count.poke(verticesIn.size.U)
          for ((port, point) <- dut.io.polygon.points.zip(points)) {
            port.x.poke(point.x.S)
            port.y.poke(point.y.S)
          }
          for (front <- Seq(true, false); mode <- 0 to Integer.numberOfTrailingZeros(samples)) {
            dut.io.sampleMode.poke(mode.U)
            dut.io.front.poke(front.B)
            for (lane <- 0 until 4) {
              val mask = reference(points, parts, front, x + (lane & 1), y + (lane >> 1), mode, bits)
              val context = s"lane=$lane front=$front mode=$mode parts=$parts origin=($x,$y) $points"
              dut.io.masks(lane).expect(mask.U, context)
            }
          }
        }
        for (points <- Seq(square, square.reverse, wide, wide.reverse); parts <- 0 to 3) check(points, parts, 0, 0)
        check(Vector(q(1, 1), q(7, 1), q(1, 1), q(7, 7)), 3, 0, 0)
        check(Vector.fill(vertices)(q(3, 3)), allParts, -1, -1)
        check(wide, 3, Int.MinValue, Int.MaxValue - 1)
        for (i <- 0 until 96) {
          def coord(): BigInt = if (i % 2 == 0) BigInt(rng.nextLong()) else quarter * (rng.nextInt(33) - 16)
          val points = Vector.fill(vertices)(Point(coord(), coord()))
          val parts = if (i < vertices - 2) 1 << i else rng.nextInt(allParts + 1)
          check(points, parts, rng.nextInt(5) - 2, rng.nextInt(5) - 2)
        }
      }
    }
  }
}
