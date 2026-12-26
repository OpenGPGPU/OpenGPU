package opengpu.graphics

import chisel3._
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec

import scala.util.Random

class ClipFanCoverageSpec extends AnyFlatSpec {
  private case class Point(x: BigInt, y: BigInt)
  private val vertices = PrimitiveClipStage.MaxVertices
  private val allParts = (1 << (vertices - 2)) - 1

  private def resetCoverage(dut: ClipFanCoverage): Unit = {
    dut.io.in.valid.poke(false.B)
    dut.io.out.ready.poke(false.B)
    dut.reset.poke(true.B)
    dut.clock.step()
    dut.reset.poke(false.B)
    dut.io.in.ready.expect(true.B)
    dut.io.out.valid.expect(false.B)
  }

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
      simulate(new ClipFanCoverage(g, 8)) { dut =>
        resetCoverage(dut)
        dut.io.out.ready.poke(true.B)
        val rng = new Random(0xc11f + bits)
        val quarter = BigInt(1) << (bits - 2)
        val lo = BigInt(Long.MinValue)
        val hi = BigInt(Long.MaxValue)
        def q(x: Int, y: Int) = Point(quarter * x, quarter * y)
        val square = Vector(q(1, 1), q(7, 1), q(7, 7), q(1, 7))
        val wide = Vector(Point(lo, lo), Point(hi, lo), Point(hi, hi), Point(lo, hi))
        def check(verticesIn: Vector[Point], parts: Int, x: Int, y: Int): Unit = {
          val points = verticesIn.padTo(vertices, verticesIn.head)
          dut.io.in.bits.x.poke(x.S)
          dut.io.in.bits.y.poke(y.S)
          dut.io.polygon.parts.poke(parts.U)
          dut.io.polygon.count.poke(verticesIn.size.U)
          for ((port, point) <- dut.io.polygon.points.zip(points)) {
            port.x.poke(point.x.S)
            port.y.poke(point.y.S)
          }
          for (front <- Seq(true, false); mode <- 0 to Integer.numberOfTrailingZeros(samples)) {
            dut.io.sampleMode.poke(mode.U)
            dut.io.front.poke(front.B)
            dut.io.in.ready.expect(true.B)
            dut.io.in.valid.poke(true.B)
            dut.clock.step()
            dut.io.in.valid.poke(false.B)
            var cycles = 0
            while (!dut.io.out.valid.peek().litToBoolean && cycles < 32) {
              dut.clock.step()
              cycles += 1
            }
            dut.io.out.valid.expect(true.B)
            for (lane <- 0 until 4) {
              val mask = reference(points, parts, front, x + (lane & 1), y + (lane >> 1), mode, bits)
              val context = s"lane=$lane front=$front mode=$mode parts=$parts origin=($x,$y) $points"
              dut.io.out.bits(lane).expect(mask.U, context)
            }
            dut.clock.step()
            dut.io.out.valid.expect(false.B)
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

  it should "reserve all eight results through stalls, wrap and back-to-back spoke boundaries" in {
    val g = GraphicsConfig(screenWidth = 8, screenHeight = 8, subPixelBits = 8, maxSampleCount = 4)
    simulate(new ClipFanCoverage(g, 8)) { dut =>
      resetCoverage(dut)
      val points = Vector((0, 5), (1, 1), (4, 0), (6, 1), (8, 3), (8, 5), (6, 7), (3, 8), (1, 7))
        .map { case (x, y) => Point(x << 8, y << 8) }
      for ((port, point) <- dut.io.polygon.points.zip(points)) {
        port.x.poke(point.x.S)
        port.y.poke(point.y.S)
      }
      dut.io.polygon.count.poke(vertices.U)
      dut.io.sampleMode.poke(2.U)
      dut.io.front.poke(true.B)
      // Cancel a full set of reservations while one output is held and
      // later edges are still in flight. No pre-reset mask may retire.
      dut.io.polygon.parts.poke(allParts.U)
      dut.io.in.bits.x.poke(0.S)
      dut.io.in.bits.y.poke(0.S)
      dut.io.in.valid.poke(true.B)
      dut.clock.step(8)
      dut.io.in.ready.expect(false.B)
      dut.io.in.valid.poke(false.B)
      dut.clock.step(24)
      dut.io.out.valid.expect(true.B)
      resetCoverage(dut)
      for (_ <- 0 until 32) {
        dut.io.out.valid.expect(false.B)
        dut.clock.step()
      }
      val requests = Vector.tabulate(32)(i => ((i % 8) - 1, (i / 8) * 2))
      for ((parts, interval) <- Seq((allParts, 15), (0x45, 15), (3, 5), (0, 1))) {
        dut.io.polygon.parts.poke(parts.U)
        val expected = requests.map { case (x, y) =>
          Vector.tabulate(4)(i => reference(points, parts, true, x + (i & 1), y + (i >> 1), 2, 8))
        }
        if (parts != 0) assert(expected.distinct.size >= 4)
        var sent = 0
        var received = 0
        var cycle = 0
        var previous = -1
        var stalled = false
        while (received < requests.size && cycle < 800) {
          val ready = cycle >= 140
          dut.io.out.ready.poke(ready.B)
          dut.io.in.valid.poke((sent < requests.size).B)
          if (sent < requests.size) {
            dut.io.in.bits.x.poke(requests(sent)._1.S)
            dut.io.in.bits.y.poke(requests(sent)._2.S)
          }
          val credit = sent - received < 8
          dut.io.in.ready.expect(credit.B)
          if (credit && sent < requests.size) sent += 1
          if (stalled) dut.io.out.valid.expect(true.B)
          val valid = dut.io.out.valid.peek().litToBoolean
          stalled = valid && !ready
          if (valid) {
            assert(received < sent)
            for (i <- 0 until 4) dut.io.out.bits(i).expect(expected(received)(i).U)
            if (ready) {
              if (received > 8 && interval > 1) assert(cycle - previous == interval)
              previous = cycle
              received += 1
            }
          }
          if (cycle == 139) assert(sent == 8 && received == 0 && stalled)
          dut.clock.step()
          cycle += 1
        }
        assert(received == requests.size)
        dut.io.out.valid.expect(false.B)
      }
    }
  }
}
