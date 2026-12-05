package opengpu.graphics

import chisel3._
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec

class AstcLdrEndpointUnitSpec extends AnyFlatSpec {
  import WindowRecordTest.zero
  private def blue(r: Int, g: Int, b: Int, a: Int): Vector[Int] = Vector((r + b) >> 1, (g + b) >> 1, b, a)
  private def clamp8(v: Int): Int = math.max(0, math.min(255, v))
  private def reference(cem: Int, encoded: Seq[Int], w: Int, srgb: Boolean = false): (Int, Seq[Int]) = {
    val legal = Set(0, 1, 4, 5, 6, 8, 9, 10, 12, 13)
    if (!legal(cem)) return (1, Vector(0, 0, 0, 0))
    val v =
      if (Set(5, 9, 13)(cem))
        encoded
          .grouped(2)
          .flatMap { case Seq(base, offset) =>
            Seq(base / 2 + 128 * (offset / 128), ((offset / 2 + 32) % 64) - 32)
          }
          .toVector
      else encoded
    val t0a = v(1); val t1a = v(3); val t2a = v(5); val t3a = v(7)
    val s0 = v(0) + v(2) + v(4); val s1 = v(1) + v(3) + v(5)
    var (a, b) = cem match {
      case 0 => (Vector(v(0), v(0), v(0), 255), Vector(v(1), v(1), v(1), 255))
      case 1 => {
        val l0 = (v(0) >> 2) | (v(1) & 0xc0); val l1 = math.min(255, l0 + (v(1) & 0x3f));
        (Vector(l0, l0, l0, 255), Vector(l1, l1, l1, 255))
      }
      case 4 => (Vector(v(0), v(0), v(0), v(2)), Vector(v(1), v(1), v(1), v(3)))
      case 5 => (Vector(v(0), v(0), v(0), v(2)), Vector(v(0) + t0a, v(0) + t0a, v(0) + t0a, v(2) + t1a))
      case 6 => (Vector((v(0) * v(3)) >> 8, (v(1) * v(3)) >> 8, (v(2) * v(3)) >> 8, 255), Vector(v(0), v(1), v(2), 255))
      case 8 =>
        if (s1 >= s0) (Vector(v(0), v(2), v(4), 255), Vector(v(1), v(3), v(5), 255))
        else (blue(v(1), v(3), v(5), 255), blue(v(0), v(2), v(4), 255))
      case 9 =>
        if (t0a + t1a + t2a >= 0) (Vector(v(0), v(2), v(4), 255), Vector(v(0) + t0a, v(2) + t1a, v(4) + t2a, 255))
        else (blue(v(0) + t0a, v(2) + t1a, v(4) + t2a, 255), blue(v(0), v(2), v(4), 255))
      case 10 =>
        (Vector((v(0) * v(3)) >> 8, (v(1) * v(3)) >> 8, (v(2) * v(3)) >> 8, v(4)), Vector(v(0), v(1), v(2), v(5)))
      case 12 =>
        if (s1 >= s0) (Vector(v(0), v(2), v(4), v(6)), Vector(v(1), v(3), v(5), v(7)))
        else (blue(v(1), v(3), v(5), v(7)), blue(v(0), v(2), v(4), v(6)))
      case _ =>
        if (t0a + t1a + t2a >= 0)
          (Vector(v(0), v(2), v(4), v(6)), Vector(v(0) + t0a, v(2) + t1a, v(4) + t2a, v(6) + t3a))
        else (blue(v(0) + t0a, v(2) + t1a, v(4) + t2a, v(6) + t3a), blue(v(0), v(2), v(4), v(6)))
    }
    if (cem == 5 || cem == 9 || cem == 13) { a = a.map(clamp8); b = b.map(clamp8) }
    val out = (0 until 4).map { c =>
      val ca = if (srgb) 256 * a(c) + 128 else 257 * a(c)
      val cb = if (srgb) 256 * b(c) + 128 else 257 * b(c)
      ((ca * (64 - w) + cb * w + 32) >> 6) & 0xffff
    }
    (0, out)
  }
  behavior of "AstcLdrEndpointUnit"
  it should "decode every LDR endpoint mode and interpolate by weight" in {
    simulate(new AstcLdrEndpointUnit) { d =>
      zero(d.io); d.reset.poke(true.B); d.clock.step(); d.reset.poke(false.B)
      val random = new scala.util.Random(0x454e4450); var tag = 0; var checked = 0
      for (cem <- Seq(0, 1, 4, 5, 6, 8, 9, 10, 12, 13)) {
        for (_ <- 0 until 12) {
          val v = Seq.fill(8)(random.nextInt(256)); val w = Seq(0, 1, 7, 32, 63, 64)(random.nextInt(6))
          val want = reference(cem, v, w)
          tag = (tag + 1) & 0xff; val q = d.io.in.bits; zero(q); q.tag.poke(tag.U); q.cem.poke(cem.U);
          q.weight.poke(w.U)
          v.zipWithIndex.foreach { case (x, i) => q.values(i).poke(x.U) }
          d.io.in.valid.poke(true.B); var n = 0;
          while (!d.io.in.ready.peek().litToBoolean && n < 20) { d.clock.step(); n += 1 }
          assert(d.io.in.ready.peek().litToBoolean); d.clock.step(); d.io.in.valid.poke(false.B); zero(q)
          n = 0; while (!d.io.out.valid.peek().litToBoolean && n < 30) { d.clock.step(); n += 1 }
          assert(n < 30); val o = d.io.out.bits; o.tag.expect(tag.U); o.status.expect(want._1.U)
          for (c <- 0 until 4) {
            val got = o.rgba(c).peek().litValue;
            assert(got == BigInt(want._2(c)), s"cem=$cem v=$v w=$w c=$c got=$got want=${want._2(c)}")
          }
          d.io.out.ready.poke(true.B); d.clock.step(); d.io.out.ready.poke(false.B); checked += 1
        }
      }
      for (cem <- Seq(2, 3, 7, 11, 14, 15)) {
        tag = (tag + 1) & 0xff; val q = d.io.in.bits; zero(q); q.tag.poke(tag.U); q.cem.poke(cem.U); q.weight.poke(32.U)
        d.io.in.valid.poke(true.B); d.clock.step(); d.io.in.valid.poke(false.B)
        var n = 0; while (!d.io.out.valid.peek().litToBoolean && n < 30) { d.clock.step(); n += 1 }
        d.io.out.bits.status.expect(1.U); d.io.out.bits.rgba.foreach(_.expect(0.U))
        d.io.out.ready.poke(true.B); d.clock.step(); d.io.out.ready.poke(false.B)
      }
      info(s"ASTC_ENDPOINTS ldrModes10=true randomChecks=$checked hdrRejected=true unorm16Interpolation=true")
    }
  }
  it should "apply the second weight to the selected dual-plane component" in {
    simulate(new AstcLdrEndpointUnit) { d =>
      zero(d.io); d.reset.poke(true.B); d.clock.step(); d.reset.poke(false.B)
      val random = new scala.util.Random(0x4455414c); var tag = 0; var checked = 0
      for (cem <- Seq(0, 1, 4, 5, 6, 8, 9, 10, 12, 13); _ <- 0 until 8) {
        val v = Seq.fill(8)(random.nextInt(256)); val w0 = random.nextInt(65); val w1 = random.nextInt(65)
        val comp = random.nextInt(4)
        val want0 = reference(cem, v, w0)._2; val want1 = reference(cem, v, w1)._2
        val want = (0 until 4).map(c => if (c == comp) want1(c) else want0(c))
        tag = (tag + 1) & 0xff; val q = d.io.in.bits; zero(q); q.tag.poke(tag.U); q.cem.poke(cem.U)
        q.weight.poke(w0.U); q.weight2.poke(w1.U); q.dualPlane.poke(true.B); q.plane2Component.poke(comp.U)
        v.zipWithIndex.foreach { case (x, i) => q.values(i).poke(x.U) }
        d.io.in.valid.poke(true.B); var n = 0;
        while (!d.io.in.ready.peek().litToBoolean && n < 20) { d.clock.step(); n += 1 }
        assert(d.io.in.ready.peek().litToBoolean); d.clock.step(); d.io.in.valid.poke(false.B); zero(q)
        n = 0; while (!d.io.out.valid.peek().litToBoolean && n < 30) { d.clock.step(); n += 1 }
        assert(n < 30); val o = d.io.out.bits; o.status.expect(0.U)
        for (c <- 0 until 4) {
          val got = o.rgba(c).peek().litValue;
          assert(got == BigInt(want(c)), s"cem=$cem c=$c comp=$comp got=$got want=${want(c)}")
        }
        d.io.out.ready.poke(true.B); d.clock.step(); d.io.out.ready.poke(false.B); checked += 1
      }
      info(s"ASTC_ENDPOINT_DUAL checks=$checked components=4 weights=true")
    }
  }
  it should "expand sRGB endpoints with the half-step low byte" in {
    simulate(new AstcLdrEndpointUnit) { d =>
      zero(d.io); d.reset.poke(true.B); d.clock.step(); d.reset.poke(false.B)
      val random = new scala.util.Random(0x53524742); var tag = 0; var checked = 0
      for (cem <- Seq(0, 1, 4, 5, 6, 8, 9, 10, 12, 13); _ <- 0 until 8) {
        val v = Seq.fill(8)(random.nextInt(256)); val w = random.nextInt(65)
        val want = reference(cem, v, w, srgb = true)
        tag = (tag + 1) & 0xff; val q = d.io.in.bits; zero(q); q.tag.poke(tag.U); q.cem.poke(cem.U); q.weight.poke(w.U);
        q.srgb.poke(true.B)
        v.zipWithIndex.foreach { case (x, i) => q.values(i).poke(x.U) }
        d.io.in.valid.poke(true.B); var n = 0;
        while (!d.io.in.ready.peek().litToBoolean && n < 20) { d.clock.step(); n += 1 }
        assert(d.io.in.ready.peek().litToBoolean); d.clock.step(); d.io.in.valid.poke(false.B); zero(q)
        n = 0; while (!d.io.out.valid.peek().litToBoolean && n < 30) { d.clock.step(); n += 1 }
        assert(n < 30); val o = d.io.out.bits; o.status.expect(0.U)
        for (c <- 0 until 4) {
          val got = o.rgba(c).peek().litValue;
          assert(got == BigInt(want._2(c)), s"cem=$cem c=$c got=$got want=${want._2(c)}");
          assert(o.rgba8(c).peek().litValue == BigInt(want._2(c) >> 8), s"cem=$cem c=$c unorm8")
        }
        d.io.out.ready.poke(true.B); d.clock.step(); d.io.out.ready.poke(false.B); checked += 1
      }
      info(s"ASTC_ENDPOINT_SRGB checks=$checked halfStepAllChannels=true")
    }
  }
  it should "transfer packed base bits, signed offsets and sRGB alpha exactly" in {
    simulate(new AstcLdrEndpointUnit) { d =>
      zero(d.io); d.reset.poke(true.B); d.clock.step(); d.reset.poke(false.B)
      val luminance = Vector(36, 0x8a, 20, 0x7e, 0, 0, 0, 0)
      val negativeRgb = Vector(40, 0x7e, 80, 0x7a, 120, 0x78, 64, 0x84)
      def check(cem: Int, values: Vector[Int], weight: Int, expected: Vector[Int], srgb: Boolean = false): Unit = {
        val q = d.io.in.bits
        q.cem.poke(cem.U); q.weight.poke(weight.U); q.srgb.poke(srgb.B)
        values.zipWithIndex.foreach { case (v, c) => q.values(c).poke(v.U) }
        d.io.in.valid.poke(true.B); d.io.in.ready.expect(true.B); d.clock.step(); d.io.in.valid.poke(false.B)
        d.io.out.valid.expect(true.B); d.io.out.bits.status.expect(0.U)
        expected.zipWithIndex.foreach { case (v, c) => d.io.out.bits.rgba(c).expect(v.U) }
        d.io.out.ready.poke(true.B); d.clock.step(); d.io.out.ready.poke(false.B)
      }
      check(5, luminance, 0, Vector(146, 146, 146, 10).map(_ * 257))
      check(5, luminance, 64, Vector(151, 151, 151, 9).map(_ * 257))
      check(9, negativeRgb, 0, Vector(37, 46, 56, 255).map(_ * 257))
      check(9, negativeRgb, 64, Vector(40, 50, 60, 255).map(_ * 257))
      check(13, negativeRgb, 0, Vector(37, 46, 56, 162).map(_ * 257))
      check(13, negativeRgb, 64, Vector(40, 50, 60, 160).map(_ * 257))
      check(4, Vector(0, 0, 0, 1, 0, 0, 0, 0), 32, Vector(128, 128, 128, 256), srgb = true)
    }
  }
}
