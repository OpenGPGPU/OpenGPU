package opengpu.graphics

import chisel3._
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec

class FragmentInterpolationQueryUnitSpec extends AnyFlatSpec {
  import Fp32ViewportReference.{calc, decode, fp, pack}
  import FragmentInterpolationLocationMode.{center, centroid, offset, sample}
  import FragmentInterpolationQueryStatus.{arithmetic, cancelled, invalid, ok}
  import WindowRecordTest.zero

  private val shader = VertexShaderStageConfig(varyings = 16)
  private val graphics = GraphicsConfig(screenWidth = 4, screenHeight = 4, subPixelBits = 4)
  private val centers = Vector((8, 8), (24, 8), (8, 24), (24, 24)).map { case (x, y) => (BigInt(x), BigInt(y)) }
  private val values = Vector.tabulate(3, 64)((v, c) => fp(c + Vector(-2, 10, 6)(v)))

  private case class Primitive(
      kind: Int,
      vertices: Vector[(BigInt, BigInt)],
      reciprocalW: Vector[Double] = Vector(1, 2, 4),
      words: Vector[Vector[BigInt]] = values,
      flat: BigInt = 0,
      linear: BigInt = 0
  ) {
    private def cross(a: (BigInt, BigInt), b: (BigInt, BigInt), x: BigInt, y: BigInt): BigInt =
      (b._1 - a._1) * (y - a._2) - (b._2 - a._2) * (x - a._1)

    def area: BigInt = kind match {
      case 0 => 1
      case 1 => (vertices(1)._1 - vertices(0)._1).pow(2) + (vertices(1)._2 - vertices(0)._2).pow(2)
      case 2 => cross(vertices(0), vertices(1), vertices(2)._1, vertices(2)._2)
    }

    def edges(x: BigInt, y: BigInt): Vector[BigInt] = kind match {
      case 0 => Vector[BigInt](1, 0, 0)
      case 1 =>
        val a = vertices(0)
        val b = vertices(1)
        val along = (x - a._1) * (b._1 - a._1) + (y - a._2) * (b._2 - a._2)
        Vector(area - along, along, BigInt(0))
      case 2 => Vector.tabulate(3)(i => cross(vertices((i + 1) % 3), vertices((i + 2) % 3), x, y))
    }

    def expected(lane: Int, component: Int, dx: Double = 0, dy: Double = 0): BigInt = {
      if (kind == 0 || flat.testBit(component)) return words(0)(component)
      val (x, y) = centers(lane)
      val s = edges(x + math.rint(16 * dx).toLong, y + math.rint(16 * dy).toLong)
      val edge = FragmentInterpolationReference.edge _
      val weights = Vector.tabulate(3) { i =>
        if (i > kind) edge(0)
        else if (linear.testBit(component)) edge(s(i))
        else calc(edge(s(i)), decode(fp(reciprocalW(i))), 2)
      }
      val denominator =
        if (linear.testBit(component)) edge(area) else calc(calc(weights(0), weights(1), 0), weights(2), 0)
      val products = Vector.tabulate(3) { i =>
        calc(weights(i), decode(if (i <= kind) words(i)(component) else BigInt(0)), 2)
      }
      pack(calc(calc(calc(products(0), products(1), 0), products(2), 0), denominator, 3))
    }
  }

  private val triangle = Primitive(2, Vector((0, 0), (64, 0), (0, 64)).map { case (x, y) => (BigInt(x), BigInt(y)) })

  private class Driver(d: FragmentInterpolationQueryUnit) {
    zero(d.io)
    d.reset.poke(true.B)
    d.clock.step()
    d.reset.poke(false.B)
    private var tag = 0

    def bind(
        primitive: Primitive = triangle,
        sampleMode: Int = 2,
        coverage: Vector[Int] = Vector(15, 2, 0, 10),
        slots: Int = 16
    ): Unit = {
      val q = d.io.bind.bits
      val clipped = q.primitive.clipped.primitive
      d.io.bind.ready.expect(true.B)
      q.sampleMode.poke(sampleMode.U)
      q.linearMask.poke(primitive.linear.U)
      clipped.kind.poke(primitive.kind.U)
      clipped.vertexCount.poke((primitive.kind + 1).U)
      clipped.varyingSlots.poke(slots.U)
      clipped.flatMask.poke(primitive.flat.U)
      for (v <- 0 until 3) {
        val window = q.primitive.vertices(v)
        window.screenX.poke(primitive.vertices(v)._1.S)
        window.screenY.poke(primitive.vertices(v)._2.S)
        val w = decode(fp(primitive.reciprocalW(v)))
        window.reciprocalW.negative.poke(w.sign.B)
        window.reciprocalW.exponent.poke(w.exponent.S)
        window.reciprocalW.significand.poke(w.sig.U)
        window.reciprocalW.special.poke(0.U)
        for (c <- 0 until 64) clipped.vertices(v).varyings(c / 4)(c % 4).poke(primitive.words(v)(c).U)
      }
      for ((xy, i) <- centers.zipWithIndex) {
        val r = q.quad.lanes(i)
        val e = primitive.edges(xy._1, xy._2)
        r.x.poke((i % 2).S)
        r.y.poke((i / 2).S)
        r.e0.poke(e(0).S)
        r.e1.poke(e(1).S)
        r.e2.poke(e(2).S)
        r.area.poke(primitive.area.S)
        r.coverageMask.poke(coverage(i).U)
        r.covered.poke((coverage(i) != 0).B)
      }
      d.io.bind.valid.poke(true.B)
      d.clock.step()
      d.io.bind.valid.poke(false.B)
      zero(q)
    }

    def issue(mode: Int, lane: Int, component: Int, index: Int = 0, dx: Double = 0, dy: Double = 0): Unit = {
      tag += 1
      val q = d.io.query.bits
      d.io.query.ready.expect(true.B)
      q.tag.poke(tag.U)
      q.mode.poke(mode.U)
      q.lane.poke(lane.U)
      q.component.poke(component.U)
      q.sampleIndex.poke(index.S)
      q.offset(0).poke(fp(dx).U)
      q.offset(1).poke(fp(dy).U)
      d.io.query.valid.poke(true.B)
      d.clock.step()
      d.io.query.valid.poke(false.B)
      zero(q)
    }

    def expectReply(status: Int, value: BigInt = 0, cancelHeld: Boolean = false): Unit = {
      var clocks = 0
      while (!d.io.reply.valid.peek().litToBoolean && clocks < 300) {
        d.clock.step()
        clocks += 1
      }
      d.io.reply.valid.expect(true.B)
      for (_ <- 0 until 3) {
        d.io.bind.ready.expect(false.B)
        d.io.release.ready.expect(false.B)
        d.io.query.ready.expect(false.B)
        d.io.reply.bits.tag.expect(tag.U)
        d.io.reply.bits.status.expect(status.U)
        d.io.reply.bits.value.expect(value.U)
        d.io.cancel.poke(cancelHeld.B)
        d.clock.step()
      }
      d.io.cancel.poke(false.B)
      d.io.reply.ready.poke(true.B)
      d.clock.step()
      d.io.reply.ready.poke(false.B)
      d.io.reply.valid.expect(false.B)
    }

    def release(): Unit = {
      d.io.release.valid.poke(true.B)
      d.io.release.ready.expect(true.B)
      d.io.query.ready.expect(false.B)
      d.clock.step()
      d.io.release.valid.poke(false.B)
      d.io.query.ready.expect(false.B)
    }
  }

  behavior of "FragmentInterpolationQueryUnit"

  it should "evaluate all four locations from the retained sixteen-slot primitive" in {
    simulate(new FragmentInterpolationQueryUnit(shader, graphics)) { d =>
      val t = new Driver(d)
      d.io.query.ready.expect(false.B)
      val mixed = triangle.copy(linear = BigInt(1) << 62)
      t.bind(mixed)
      t.issue(center, 3, 62)
      t.expectReply(ok, mixed.expected(3, 62))
      t.issue(center, 3, 61)
      t.expectReply(ok, mixed.expected(3, 61))
      for (((x, y), i) <- Vector((-0.25, -0.25), (0.25, -0.25), (-0.25, 0.25), (0.25, 0.25)).zipWithIndex) {
        // Lane 3 only covers samples 1 and 3. Explicit sample reads still use every programmed position.
        t.issue(sample, 3, 62, i)
        t.expectReply(ok, mixed.expected(3, 62, x, y))
      }
      t.issue(centroid, 3, 62)
      t.expectReply(ok, mixed.expected(3, 62, 0.25, -0.25))
      t.issue(centroid, 2, 61)
      t.expectReply(ok, triangle.expected(2, 61))
      t.issue(offset, 3, 62, dx = 0.15625, dy = -0.21875)
      t.expectReply(ok, mixed.expected(3, 62, 0.15625, -0.21875))
      t.issue(sample, 0, 0, index = 8)
      t.expectReply(invalid)
      t.issue(center, 0, 64)
      t.expectReply(invalid)
      t.issue(offset, 0, 0, dx = 0.75)
      t.expectReply(invalid)
      t.release()

      val reverse = triangle.copy(vertices = triangle.vertices.reverse)
      t.bind(reverse, 1, Vector(3, 2, 0, 1))
      t.issue(sample, 1, 63, index = 1)
      t.expectReply(ok, reverse.expected(1, 63, 0.25, 0.25))
      t.issue(sample, 1, 63, index = -1)
      t.expectReply(invalid)
      t.release()

      t.bind(sampleMode = 0, coverage = Vector(1, 1, 0, 1))
      t.issue(sample, 0, 0, index = Int.MinValue)
      t.expectReply(ok, triangle.expected(0, 0))
      t.release()
    }
  }

  it should "retain line projection flat bits and extrapolated edges wider than signed64" in {
    simulate(new FragmentInterpolationQueryUnit(shader, graphics)) { d =>
      val t = new Driver(d)
      val raw = BigInt("ffc01234", 16)
      val line = Primitive(
        1,
        Vector((0, 0), (64, 32), (1, 1)).map { case (x, y) => (BigInt(x), BigInt(y)) },
        words = values.updated(0, values(0).updated(63, raw)),
        flat = BigInt(1) << 63,
        linear = BigInt(1) << 62
      )
      t.bind(line)
      t.issue(offset, 0, 62, dx = -0.5, dy = 0.5)
      t.expectReply(ok, line.expected(0, 62, -0.5, 0.5))
      t.issue(sample, 1, 63, index = 3)
      t.expectReply(ok, raw)
      t.release()

      val point = line.copy(kind = 0, flat = 0)
      t.bind(point)
      t.issue(centroid, 2, 63)
      t.expectReply(ok, raw)
      t.release()

      val wide = triangle.copy(
        vertices = Vector((BigInt(0), BigInt(0)), (BigInt(16), BigInt(0)), (BigInt(0), BigInt(1) << 58)),
        reciprocalW = Vector(4, 1, 1),
        words = Vector(Vector.fill(64)(fp(0)), Vector.fill(64)(fp(1)), Vector.fill(64)(fp(0)))
      )
      assert(wide.edges(32, 0)(1) == (BigInt(1) << 63))
      t.bind(wide)
      t.issue(offset, 1, 0, dx = 0.5, dy = -0.5)
      t.expectReply(ok, fp(-1))
      t.release()

      val zeroDenominator = wide.copy(reciprocalW = Vector(2, 1, 2))
      t.bind(zeroDenominator)
      t.issue(offset, 1, 0, dx = 0.5, dy = -0.5)
      t.expectReply(arithmetic)
      t.release()
    }
  }

  it should "drain a cancelled query and preserve an already offered reply before rebinding" in {
    simulate(new FragmentInterpolationQueryUnit(shader, graphics)) { d =>
      val t = new Driver(d)
      t.bind(slots = 15)
      t.issue(center, 1, 60)
      t.expectReply(invalid)
      t.issue(offset, 0, 59, dx = 0.5, dy = -0.5)
      d.clock.step(9)
      d.io.cancel.poke(true.B)
      d.clock.step()
      d.io.cancel.poke(false.B)
      t.expectReply(cancelled)
      d.io.query.ready.expect(false.B)

      t.bind()
      t.issue(sample, 0, 63, index = 0)
      t.expectReply(ok, triangle.expected(0, 63, -0.25, -0.25), cancelHeld = true)
      d.io.query.ready.expect(false.B)
      t.bind()
      t.issue(center, 0, 63)
      t.expectReply(ok, triangle.expected(0, 63))
      t.release()
    }
  }
}
