package opengpu.graphics

import chisel3._
import chisel3.reflect.DataMirror
import chisel3.util.HasBlackBoxInline
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec
import scala.collection.mutable
import java.nio.file.{Files, Paths}

private class ParallelTypedColorMacroResources extends BlackBox with HasBlackBoxInline {
  val io = IO(new Bundle { val present = Output(Bool()) })
  setInline(
    "ParallelTypedColorMacroResources.sv",
    "module ParallelTypedColorMacroResources(output present); assign present=1'b1; endmodule\n" +
      Files.readString(Paths.get("depends/asap7_sram_0p0/generated/verilog/srambank_64x4x64_6t122.v"))
  )
}
private class MacroParallelTypedColorStore(p: TypedTileColorConfig) extends TypedTileColorStore(p, true) {
  val macroModelPresent = IO(Output(Bool()))
  private val resources = Module(new ParallelTypedColorMacroResources)
  macroModelPresent := resources.io.present
}

private class AdvancedTileBlendAdmission extends Module {
  val io = IO(new Bundle {
    val state = Input(new TypedBlendState)
    val ordinaryInvalid = Output(Bool()); val advancedInvalid = Output(Bool())
    val nativeVersion1 = Output(Bool()); val nativeVersion2 = Output(Bool())
    val ordinarySelectedInvalid = Output(Bool()); val advancedSelectedInvalid = Output(Bool())
    val ordinaryMask = Output(UInt(4.W)); val advancedMask = Output(UInt(4.W))
  })
  io.ordinaryInvalid := TypedBlendState.invalidDraw(io.state)
  io.advancedInvalid := TypedBlendState.invalidDraw(io.state, true)
  io.nativeVersion1 := TypedBlendState.legalDrawVersion(1.U, io.state)
  io.nativeVersion2 := TypedBlendState.legalDrawVersion(2.U, io.state)
  io.ordinarySelectedInvalid := TypedBlendState.invalid(TypedBlendState.select(io.state, 0.U))
  io.advancedSelectedInvalid := TypedBlendState.invalid(TypedBlendState.select(io.state, 0.U, true))
  io.ordinaryMask := TypedBlendState.channelMask(io.state, 0.U)
  io.advancedMask := TypedBlendState.channelMask(io.state, 0.U, true)
}

class TypedTileColorStoreSpec extends AnyFlatSpec {
  protected def parallelLanes: Boolean = false
  protected def advancedBlend: Boolean = false
  protected def wordPorts: Int = 4
  private def model(p: TypedTileColorConfig = TypedTileColorConfig(), macros: Boolean = false): TypedTileColorStore =
    if (macros)
      new MacroParallelTypedColorStore(
        p.copy(parallelLanes = parallelLanes, streamingWordPorts = wordPorts, advancedBlend = advancedBlend)
      )
    else
      new TypedTileColorStore(
        p.copy(parallelLanes = parallelLanes, streamingWordPorts = wordPorts, advancedBlend = advancedBlend)
      )
  import TypedColorReference._
  private val p = TypedTileColorConfig()
  private case class View(
      name: String,
      offset: Int,
      mask: Int = 15,
      load: Int = 1,
      clear: Vector[BigInt] = Vector(fp(0.25), fp(0.5), fp(0.75), fp(1))
  )
  private def zero(d: Data): Unit = d match {
    case r: Record                                                     => r.elements.values.foreach(zero)
    case v: Vec[_]                                                     => v.foreach(zero)
    case b: Bool if DataMirror.directionOf(b) == ActualDirection.Input => b.poke(false.B)
    case s: SInt if DataMirror.directionOf(s) == ActualDirection.Input => s.poke(0.S)
    case u: UInt if DataMirror.directionOf(u) == ActualDirection.Input => u.poke(0.U)
    case _                                                             => ()
  }
  private class Driver(val d: TypedTileColorStore) {
    zero(d.io); d.reset.poke(true.B); d.clock.step(); d.reset.poke(false.B)
    var timeout = 10000
    var cycle = 0; var mode = 2; var tileLog = 3; var views = Vector.empty[View]; var blockRefill = false;
    var refillFault = false
    var pending: Option[(Int, BigInt, Boolean)] = None; var responseHeld: Option[(BigInt, Boolean)] = None
    val backing = mutable.Map.empty[Int, Int]; val model = mutable.Map.empty[Int, Int];
    val touchedWords = mutable.Set.empty[Int]
    var refillCount = 0; val refillAddresses = mutable.ArrayBuffer.empty[Int]
    def word(address: Int): BigInt =
      (0 until 8).foldLeft(BigInt(0))((x, b) => x | (BigInt(model.getOrElse(address * 8 + b, 0)) << (8 * b)))
    def tick(): Unit = {
      d.io.refill.ready.poke((!blockRefill && cycle % 3 != 0).B)
      if (responseHeld.isEmpty && pending.exists(_._1 <= cycle)) {
        responseHeld = pending.map(x => (x._2, x._3)); pending = None
      }
      d.io.refillReply.valid.poke(responseHeld.nonEmpty.B)
      responseHeld.foreach { case (data, fault) =>
        d.io.refillReply.bits.data.poke(data.U); d.io.refillReply.bits.fault.poke(fault.B)
      }
      if (responseHeld.nonEmpty && d.io.refillReply.ready.peek().litToBoolean) responseHeld = None
      if (d.io.refill.valid.peek().litToBoolean && d.io.refill.ready.peek().litToBoolean) {
        val a = d.io.refill.bits.address.peek().litValue.toInt; assert(pending.isEmpty && responseHeld.isEmpty)
        val data = (0 until 8).foldLeft(BigInt(0))((v, b) => v | (BigInt(backing.getOrElse(a * 8 + b, 0)) << (8 * b)))
        pending = Some((cycle + 4, data, refillFault)); refillCount += 1; refillAddresses += a
      }
      d.clock.step(); cycle += 1
    }
    def until(condition: => Boolean): Unit = {
      var n = 0; while (!condition && n < timeout) { tick(); n += 1 };
      assert(condition, s"typed tile stalled cycle=$cycle refills=$refillCount")
    }
    def identity(q: GraphicsWorkIdentity): Unit = { q.context.poke(7.U); q.pass.poke(8.U); q.generation.poke(9.U) }
    def prepare(v: Vector[View], m: Int = 2, log: Int = 3, reserved: Int = 64): Unit = {
      views = v; mode = m; tileLog = log; model.clear(); backing.clear(); touchedWords.clear()
      val b = d.io.begin.bits; zero(b); b.version.poke(1.U); identity(b.identity); b.tileLog2.poke(log.U)
      b.tileWidth.poke((1 << log).U); b.tileHeight.poke((1 << log).U); b.sampleMode.poke(m.U);
      b.reservedBytes.poke(reserved.U)
      for ((view, i) <- v.zipWithIndex) {
        val c = b.colors(i); c.enabled.poke(true.B); c.format.poke(TypedColorFormat.id(view.name).U)
        c.offset.poke(view.offset.U); c.channelMask.poke(view.mask.U); c.loadOp.poke(view.load.U);
        c.clear.zip(view.clear).foreach { case (x, y) => x.poke(y.U) }
        val f = format(view.name); val clear = encode(view.name, view.clear)._1;
        val span = (1 << (2 * log + m)) * f.bytes
        for (n <- 0 until span) {
          val value =
            if (view.load == 0) (view.offset + n * 73 + 19) & 255
            else if (view.load == 2) 0
            else ((clear >> (8 * (n % f.bytes))) & 255).toInt
          model(view.offset + n) = value; backing(view.offset + n) = value
        }
      }
      for (n <- 0 until reserved) model(n) = 0x5a
    }
    def begin(waitUntilReady: Boolean = true): Unit = {
      d.io.begin.valid.poke(true.B); until(d.io.begin.ready.peek().litToBoolean); tick(); d.io.begin.valid.poke(false.B)
      if (waitUntilReady) until(d.io.in.ready.peek().litToBoolean || d.io.completion.valid.peek().litToBoolean)
    }
    def maintenance(
        address: Int,
        write: Boolean = false,
        data: BigInt = 0,
        mask: Int = 255,
        fill: Boolean = false
    ): (BigInt, Boolean, Boolean, Boolean) = {
      d.io.maintenance.poke(true.B); d.io.memory.bits.address.poke(address.U); d.io.memory.bits.write.poke(write.B);
      d.io.memory.bits.fill.poke(fill.B)
      d.io.memory.bits.data.poke(data.U); d.io.memory.bits.byteMask.poke(mask.U); d.io.memory.valid.poke(true.B)
      until(d.io.memory.ready.peek().litToBoolean); tick(); d.io.memory.valid.poke(false.B);
      until(d.io.reply.valid.peek().litToBoolean)
      val r = d.io.reply.bits;
      val result = (
        r.data.peek().litValue,
        r.available.peek().litToBoolean,
        r.dirty.peek().litToBoolean,
        r.fault.peek().litToBoolean
      )
      val held = r.peek().litValue; for (_ <- 0 until 2) { tick(); assert(r.peek().litValue == held) }
      d.io.reply.ready.poke(true.B); tick(); d.io.reply.ready.poke(false.B); d.io.maintenance.poke(false.B); result
    }
    private def rgba(view: View, seed: Int, lane: Int): Vector[BigInt] = {
      val f = format(view.name)
      if (f.kind == 0)
        Vector(fp((seed + lane + 1) * 0.13), fp(0.5), if (seed % 2 == 0) BigInt("7fc01234", 16) else fp(1.5), fp(0.7))
      else
        Vector(
          BigInt("ffffffff", 16) - seed,
          BigInt(0x80000000L + lane),
          BigInt(123456 + seed * 17 + lane),
          BigInt(seed + lane)
        )
    }
    def packet(
        seed: Int,
        allHelpers: Boolean = false,
        x0: Option[Int] = None,
        y0: Int = 0,
        allVisible: Boolean = false,
        blend: Option[TypedBlendReference.State] = None,
        dither: Boolean = false
    ): (Int, Int, Int, Int) = {
      val b = d.io.in.bits; zero(b); blend.foreach(s => TypedBlendReference.poke(b.blend, s)); val q = b.quad;
      b.dither.poke(dither.B)
      identity(q.identity); q.sequence.poke((seed + 100).U); q.primitiveId.poke((seed + 20).U)
      q.instanceId.poke(2.U); q.partIndex.poke((seed % 7).U); q.colorSlots.poke(views.size.U); q.sampleMode.poke(mode.U)
      for ((v, i) <- views.zipWithIndex) q.colorTypes(i).poke(format(v.name).kind.U)
      val max = (1 << (1 << mode)) - 1; var wordWrites = 0; var writtenBits = 0; var locationWrites = 0; var samples = 0
      for (l <- 0 until 4) {
        val r = q.lanes(l); val x = x0.getOrElse((seed % 3) * 2) + l % 2; val y = y0 + l / 2
        val rank = if (dither) ditherRank(x, y) else -1
        val coverage = if (allHelpers || (l == 3 && !allVisible)) 0 else max
        val selected = if (allVisible) coverage else if (l == 0) coverage else if (l == 1) 1 & coverage else 0
        val locations =
          if (coverage == 0) 0 else (if (seed % 2 == 0) (1 << views.size) - 1 else 5 & ((1 << views.size) - 1))
        r.x.poke(x.S); r.y.poke(y.S); r.helper.poke((coverage == 0).B); r.coverageMask.poke(coverage.U);
        r.colorMask.poke(locations.U); b.samples(l).poke(selected.U)
        for ((v, c) <- views.zipWithIndex) {
          val values = rgba(v, seed, l); r.colors(c).zip(values).foreach { case (a, z) => a.poke(z.U) }
          val (data, mask) = encode(v.name, values, v.mask, rank); val f = format(v.name)
          if ((locations & (1 << c)) != 0 && mask != 0) for (s <- 0 until (1 << mode) if (selected & (1 << s)) != 0) {
            val byteAddress = v.offset + (((y << tileLog) + x) * (1 << mode) + s) * f.bytes
            val packed =
              (0 until f.bytes).foldLeft(BigInt(0))((z, n) => z | (BigInt(model(byteAddress + n)) << (8 * n)))
            val blendedData = blend
              .map(s => encode(v.name, TypedBlendReference.blend(v.name, values, packed, s), v.mask, rank)._1)
              .getOrElse(data)
            val shift = 8 * (byteAddress % 8); val base = byteAddress / 8
            for (w <- 0 until ((byteAddress % 8 + f.bytes + 7) / 8)) {
              val m = ((mask << shift) >> (64 * w)) & ((BigInt(1) << 64) - 1)
              if (m != 0) {
                val a = base + w; val old = word(a); val next = (old & ~m) | (((blendedData << shift) >> (64 * w)) & m)
                for (z <- 0 until 8) model(a * 8 + z) = ((next >> (8 * z)) & 255).toInt
                touchedWords += a; wordWrites += 1; writtenBits += m.bitCount
              }
            }
            locationWrites += 1
          }
        }
        if (
          selected != 0 && views.indices.exists(c =>
            (locations & (1 << c)) != 0 && encode(views(c).name, rgba(views(c), seed, l), views(c).mask)._2 != 0
          )
        ) samples += Integer.bitCount(selected)
      }
      (wordWrites, writtenBits, locationWrites, samples)
    }
    def submit(): Unit = {
      d.io.in.valid.poke(true.B); until(d.io.in.ready.peek().litToBoolean); tick(); d.io.in.valid.poke(false.B)
    }
    def output(status: Int = 0, expected: Option[(Int, Int, Int, Int)] = None): Unit = {
      until(d.io.out.valid.peek().litToBoolean); val r = d.io.out.bits; r.status.expect(status.U)
      expected.foreach { case (w, b, l, s) =>
        r.wordWrites.expect(w.U); r.writtenBits.expect(b.U); r.completedLocations.expect(l.U);
        r.touchedSamples.expect(s.U)
      }
      val held = r.peek().litValue;
      for (_ <- 0 until 3) { tick(); assert(r.peek().litValue == held); d.io.in.ready.expect(false.B) }
      d.io.out.ready.poke(true.B); tick(); d.io.out.ready.poke(false.B)
    }
    def verify(): Unit = {
      val extra = views.flatMap { v =>
        val span = (1 << (2 * tileLog + mode)) * format(v.name).bytes;
        Vector(v.offset / 8, v.offset / 8 + 1, (v.offset + span) / 8 - 1)
      }
      for (a <- (touchedWords.toVector ++ extra).distinct.sorted) {
        val (data, available, dirty, fault) = maintenance(a)
        assert(
          !fault && (available || views.exists(v =>
            v.load == 0 && a * 8 >= v.offset && a * 8 < v.offset + (1 << (2 * tileLog + mode)) * format(v.name).bytes
          ))
        )
        if (available)
          assert(data == word(a), s"tile word$a differs observed=${data.toString(16)} expected=${word(a).toString(16)}")
        if (touchedWords(a)) assert(dirty)
      }
    }
    def finish(status: Int = 0, automatic: Boolean = false): Unit = {
      if (!automatic) {
        d.io.end.valid.poke(true.B); d.io.end.bits.poke(true.B); until(d.io.end.ready.peek().litToBoolean); tick();
        d.io.end.valid.poke(false.B)
      }
      until(d.io.completion.valid.peek().litToBoolean); d.io.completion.bits.status.expect(status.U)
      val held = d.io.completion.bits.peek().litValue;
      for (_ <- 0 until 4) {
        tick(); assert(d.io.completion.bits.peek().litValue == held); d.io.begin.ready.expect(false.B)
      }
      assert(pending.isEmpty && responseHeld.isEmpty); d.io.completion.ready.poke(true.B); tick();
      d.io.completion.ready.poke(false.B); d.io.busy.expect(false.B)
    }
  }

  if (!advancedBlend) {
    it should "apply ordered dither after blending at the window position of each visible sample" in {
      simulate(model()) { d =>
        val t = new Driver(d)
        // The serial owner can blend 4 lanes x 4 samples x 4 targets per quad.
        if (!parallelLanes) t.timeout = 4 * 4 * 4 * 256
        var maxCycles = 0
        val views =
          Vector(View("RGB565", 64), View("RGBA8", 576, 11), View("RGB5_A1", 1600, 13), View("RGB10_A2", 2112))
        val blend = TypedBlendReference.State(11, 12, 4, 5, 0, 0, Vector(0.2, 0.4, 0.6, 0.8).map(fp))
        for (mode <- 0 to 2) {
          t.prepare(views, m = mode)
          t.begin()
          for (state <- Seq(None, Some(blend)); y <- Seq(0, 2); x <- Seq(0, 2)) {
            val expected = t.packet(0, x0 = Some(x), y0 = y, allVisible = true, blend = state, dither = true)
            val start = t.cycle
            t.submit()
            d.io.in.bits.dither.poke(false.B)
            t.output(expected = Some(expected))
            maxCycles = math.max(maxCycles, t.cycle - start)
            t.verify()
          }
          val masked = t.packet(2, x0 = Some(4), y0 = 4, dither = true)
          t.submit(); t.output(expected = Some(masked))
          val plain = t.packet(2, x0 = Some(6), y0 = 4)
          t.submit(); t.output(expected = Some(plain))
          t.verify(); t.finish()
        }
        info(
          s"TYPED_ORDERED_DITHER parallel=$parallelLanes positions=16 modes=1,2,4 targets=4 maxQuadCycles=$maxCycles"
        )
      }
    }
    if (parallelLanes)
      it should "cancel every clear preparation offset and reuse all cached word phases across aligned origins" in {
        simulate(model()) { d =>
          val t = new Driver(d)
          def views(seed: Int): Vector[View] = {
            val color = Vector(fp((1 + seed % 7) / 8.0), fp(0.25), fp(0.75), fp(1))
            val base = (seed % 3) * 64
            Vector(
              View("RGBA8", base + 64, clear = color),
              View("RGB8", base + 384, clear = color),
              View("RGB16F", base + 640, clear = color),
              View("RGBA32F", base + 1088, clear = color)
            )
          }
          t.prepare(views(0), m = 0); t.begin(false); val start = t.cycle
          t.until(d.io.in.ready.peek().litToBoolean || d.io.completion.valid.peek().litToBoolean)
          d.io.completion.valid.expect(false.B); val preparation = t.cycle - start; t.finish()
          for (offset <- 0 to preparation) {
            t.prepare(views(offset + 1), m = 0); t.begin(false)
            for (_ <- 0 until offset) t.tick()
            d.io.cancel.poke(true.B); t.finish(4, automatic = true); d.io.cancel.poke(false.B)
            val v = views(offset + 2); t.prepare(v, m = 0); t.begin()
            for (view <- v; word <- 0 until 6) {
              val address = view.offset / 8 + word; val read = t.maintenance(address)
              assert(
                read._1 == t.word(address) && read._2 && !read._3 && !read._4,
                s"clear preparation reuse differs offset=$offset format=${view.name} word=$word"
              )
            }
            t.finish()
          }
          info(
            s"PREPARED_CLEAR_WORDS ports=$wordPorts setupOffsets=${preparation + 1} bytePhases=6 alignedOriginPhases=3 exactPackedWords=true cancelledPreparationDrained=true healthyReuse=true"
          )
        }
      }
    it should "repeat exact clear bytes over every word of each pixel width at the highest slot addresses" in {
      simulate(model(TypedTileColorConfig(65536))) { d =>
        val t = new Driver(d); var words = 0; var updates = 0
        for (name <- Seq("R8", "RG8", "RGB8", "RGBA8", "RGB16F", "RGBA16F", "RGB32F", "RGBA32F")) {
          val span = 1024 * format(name).bytes; val first = (65536 - span) / 8; val last = 65536 / 8
          t.prepare(Vector(View(name, first * 8)), m = 2, log = 4); t.begin()
          for (a <- first until last) {
            val read = t.maintenance(a)
            assert(
              read._1 == t.word(a) && read._2 && !read._3 && !read._4,
              s"virtual clear differs format=$name word=$a"
            )
            words += 1
            if (a == first || a == last - 1 || (a - first) % 31 == 0) {
              val data = BigInt("e182c364a5468708", 16); val mask = 0xa5
              assert(!t.maintenance(a, true, data, mask)._4)
              for (b <- 0 until 8 if (mask & (1 << b)) != 0) t.model(a * 8 + b) = ((data >> (8 * b)) & 255).toInt
              val changed = t.maintenance(a); assert(changed._1 == t.word(a) && changed._2 && changed._3 && !changed._4)
              updates += 1
            }
          }
          val expected = t.packet(0, x0 = Some(14), y0 = 14, allVisible = true); t.submit();
          t.output(expected = Some(expected)); t.verify(); t.finish()
        }
        info(
          s"TYPED_COLOR_CLEAR words=$words maskedUpdates=$updates pixelBytes1x2x3x4x6x8x12x16=true highestSlotByte65535=true everyRepetitionPhase=true exactPackedNeighbors=true"
        )
      }
    }
    it should "drain cancelled accepted maintenance writes before releasing the pass and allow healthy reuse" in {
      simulate(model()) { d =>
        val t = new Driver(d)
        for (delay <- Seq(0, 1)) {
          t.prepare(Vector(View("RGB32F", 64))); t.begin()
          d.io.maintenance.poke(true.B); d.io.memory.bits.address.poke(8.U); d.io.memory.bits.write.poke(true.B)
          d.io.memory.bits.fill.poke(false.B); d.io.memory.bits.data.poke(BigInt("deadbeef", 16).U);
          d.io.memory.bits.byteMask.poke(3.U)
          d.io.memory.valid.poke(true.B); t.until(d.io.memory.ready.peek().litToBoolean); t.tick();
          d.io.memory.valid.poke(false.B)
          for (_ <- 0 until delay) t.tick()
          d.io.cancel.poke(true.B); t.tick(); d.io.cancel.poke(false.B)
          t.until(d.io.reply.valid.peek().litToBoolean); d.io.reply.bits.fault.expect(true.B)
          val held = d.io.reply.bits.peek().litValue
          for (_ <- 0 until 5) {
            t.tick(); assert(d.io.reply.bits.peek().litValue == held); d.io.completion.valid.expect(false.B);
            d.io.begin.ready.expect(false.B)
          }
          d.io.reply.ready.poke(true.B); t.tick(); d.io.reply.ready.poke(false.B); d.io.maintenance.poke(false.B);
          t.finish(4, true)
          t.prepare(Vector(View("RGB32F", 64))); t.begin(); assert(t.maintenance(8)._1 == t.word(8))
          assert(!t.maintenance(8, true, BigInt("aa", 16), 1)._4); t.model(64) = 0xaa
          assert(t.maintenance(8)._1 == t.word(8)); t.finish()
        }
        info(
          "TYPED_COLOR_MAINTENANCE_CANCEL acceptedPhases=2 heldFaultReply=true passRetained=true healthyMaskedReuse=true"
        )
      }
    }
    it should "store all36 typed formats with four MRT views, clear tags, channel masks and visibility-qualified MSAA samples" in {
      simulate(model()) { d =>
        val t = new Driver(d); var total = 0
        for ((group, index) <- names.grouped(4).zipWithIndex) {
          var offset = 64
          val views = group.zipWithIndex.map { case (name, i) =>
            val v = View(name, offset, Vector(15, 5, 10, 8)(i)); offset += 64 * 4 * format(name).bytes; v
          }.toVector
          t.prepare(views); t.begin(); d.io.begin.bits.colors(0).format.poke(63.U)
          // Protected depth/stencil prefix shares the same resident slot.
          t.maintenance(0, true, BigInt("5a5a5a5a5a5a5a5a", 16))
          for (seed <- 0 until 3) {
            val expected = t.packet(seed); t.submit(); d.io.in.bits.quad.lanes(0).colors(0)(0).poke(0.U);
            t.output(expected = Some(expected)); total += 1
          }
          val empty = t.packet(3, true); t.submit(); t.output(expected = Some(empty)); t.verify()
          assert(t.maintenance(0)._1 == BigInt("5a5a5a5a5a5a5a5a", 16)); t.finish()
        }
        info(
          s"TYPED_TILE formats=36 groups=9 MRT=4 sampleMode=4x quads=$total packedNeighbors=true componentMasks=true helperSuppression=true lateVisibilityMasks=true reservedDepthPrefix=true clearTags=true heldOutputs=true snapshots=true"
        )
      }
    }

    for (macros <- if (parallelLanes) Seq(false, true) else Seq(false))
      it should s"refill load-start words once, preserve resident updates and support discard and partial maintenance macros=$macros" in {
        simulate(model(macros = macros)) { d =>
          val t = new Driver(d)
          t.prepare(Vector(View("RGB8", 64, 7, 0), View("RGBA32UI", 832, 15, 2)), m = 1); t.begin()
          val expected = t.packet(0); t.submit(); t.output(expected = Some(expected)); assert(t.refillCount > 0)
          assert(t.refillAddresses.distinct.size == t.refillCount, "lanes fetched the same cold word more than once")
          val first = t.refillCount; val again = t.packet(0); t.submit(); t.output(expected = Some(again));
          assert(t.refillCount == first)
          t.verify(); val a = 64 / 8; val old = t.word(a);
          val (data, _, _, fault) = t.maintenance(a, true, BigInt("aa", 16), 1); assert(!fault)
          t.model(a * 8) = 0xaa; assert(t.maintenance(a)._1 == ((old & ~BigInt(255)) | 0xaa)); t.finish()
          info(
            "TYPED_TILE loadRefill=true residentReuse=true discardZero=true partialMaintenance=true taggedWordReplies=true noRepeatedRefill=true"
          )
        }
      }

    it should "reject invalid layouts and quads before updates and enforce the32KiB slot budget" in {
      simulate(model()) { d =>
        val t = new Driver(d)
        val bad = Seq[() => Unit](
          () => d.io.begin.bits.version.poke(0.U),
          () => d.io.begin.bits.tileLog2.poke(2.U),
          () => d.io.begin.bits.sampleMode.poke(3.U),
          () => d.io.begin.bits.colors(0).format.poke(63.U),
          () => d.io.begin.bits.colors(0).offset.poke(65.U),
          () => d.io.begin.bits.colors(0).loadOp.poke(3.U),
          () => d.io.begin.bits.reservedBytes.poke(128.U),
          () => d.io.begin.bits.tileWidth.poke(9.U)
        )
        for (change <- bad) { t.prepare(Vector(View("RGBA8", 64)), m = 0); change(); t.begin(); t.finish(1, true) }
        t.prepare(Vector(View("RGBA8", 64), View("R32UI", 64)), m = 0); t.begin(); t.finish(1, true)
        t.prepare(Vector.tabulate(4)(i => View("RGBA16F", 4096 + i * 8192)), log = 4, reserved = 4096); t.begin();
        t.finish(1, true)
        t.prepare(Vector.tabulate(4)(i => View("RGBA16F", 1024 + i * 2048)), log = 3, reserved = 1024); t.begin();
        t.finish()
        val malformed = Seq[() => Unit](
          () => d.io.in.bits.quad.identity.pass.poke(99.U),
          () => d.io.in.bits.quad.colorTypes(0).poke(1.U),
          () => d.io.in.bits.quad.lanes(0).x.poke(1.S),
          () => d.io.in.bits.samples(3).poke(1.U),
          () => d.io.in.bits.quad.lanes(1).x.poke(8.S),
          () => { for (l <- 0 until 4) d.io.in.bits.quad.lanes(l).x.poke((8 + l % 2).S) }
        )
        for (change <- malformed) {
          t.prepare(Vector(View("RGBA8", 64)), m = 0); t.begin(); t.packet(0); change(); t.submit(); t.output(6)
          t.until(d.io.completion.valid.peek().litToBoolean); d.io.completion.bits.wordWrites.expect(0.U);
          t.finish(6, true)
        }
        info(
          "TYPED_TILE invalidDescriptors=10 invalidQuads=6 noPartialInvalidUpdates=true slotBudget32768=true smallerTileFits=true newPassReuse=true"
        )
      }
    }

    it should "drain faulted and cancelled refill offers and retain an already offered quad completion" in {
      simulate(model()) { d =>
        val t = new Driver(d)
        t.prepare(Vector(View("RGBA32F", 64, 15, 0)), m = 0); t.begin(); t.refillFault = true; t.packet(0); t.submit();
        t.output(3)
        t.finish(3, true); t.refillFault = false
        t.prepare(Vector(View("RGBA32F", 64, 15, 0)), m = 0); t.begin(); t.blockRefill = true; t.packet(0); t.submit()
        t.until(d.io.refill.valid.peek().litToBoolean); val held = d.io.refill.bits.peek().litValue;
        d.io.cancel.poke(true.B)
        for (_ <- 0 until 7) {
          t.tick(); d.io.refill.valid.expect(true.B); assert(d.io.refill.bits.peek().litValue == held);
          d.io.completion.valid.expect(false.B)
        }
        d.io.cancel.poke(false.B); t.blockRefill = false; t.until(d.io.out.valid.peek().litToBoolean);
        d.io.out.bits.wordWrites.expect(0.U); t.output(4); t.finish(4, true)
        // Cancel between the two words of one RGBA32 record: retain/count only the committed prefix.
        t.prepare(Vector(View("RGBA32F", 64, 15, 0)), m = 0); t.begin(); t.packet(0)
        if (parallelLanes) for (lane <- 1 until 4) d.io.in.bits.samples(lane).poke(0.U)
        t.submit()
        t.until(d.io.refill.valid.peek().litToBoolean && d.io.refill.bits.address.peek().litValue == 9)
        t.blockRefill = true; d.io.cancel.poke(true.B)
        for (_ <- 0 until 7) { t.tick(); d.io.refill.valid.expect(true.B); d.io.refill.bits.address.expect(9.U) }
        d.io.cancel.poke(false.B); t.blockRefill = false; t.output(4, Some((1, 64, 0, 1))); t.finish(4, true)
        t.prepare(Vector(View("SRGB8_ALPHA8", 64)), m = 0); t.begin(); val expected = t.packet(0); t.submit()
        t.until(d.io.out.valid.peek().litToBoolean); val offered = d.io.out.bits.peek().litValue;
        d.io.cancel.poke(true.B)
        for (_ <- 0 until 7) {
          t.tick(); assert(d.io.out.bits.peek().litValue == offered); d.io.completion.valid.expect(false.B)
        }
        t.output(expected = Some(expected)); d.io.cancel.poke(false.B); t.finish(4, true)
        t.prepare(Vector(View("RGBA8", 64)), m = 0); t.begin(); val healthy = t.packet(0)
        d.io.end.valid.poke(true.B); d.io.end.bits.poke(true.B); d.io.in.valid.poke(true.B)
        d.io.in.ready.expect(true.B); d.io.end.ready.expect(false.B); t.tick(); d.io.in.valid.poke(false.B)
        t.output(expected = Some(healthy)); t.finish()
        info(
          "TYPED_TILE refillFault=true heldRefillCancel=true noCancelledRefillCommit=true partialPrefixWords=1 partialPrefixBits=64 heldQuadCompletion=true cancellationLatched=true simultaneousLastInputEnd=true healthyReuse=true"
        )
      }
    }

    for (bytes <- Seq(1024, 65536))
      it should s"support the advertised slot capacity boundary bytes=$bytes" in {
        simulate(model(TypedTileColorConfig(bytes))) { d =>
          val t = new Driver(d)
          val max = bytes == 65536
          t.prepare(
            if (max) Vector.tabulate(4)(i => View("RGBA32F", i * 16384)) else Vector(View("RGBA32F", 0)),
            m = if (max) 2 else 0,
            log = if (max) 4 else 3,
            reserved = 0
          )
          t.begin(); val edge = if (max) 16 else 8
          val expected = t.packet(0, x0 = Some(edge - 2), y0 = edge - 2, allVisible = true)
          if (max) assert(expected == (128, 8192, 64, 16))
          t.submit(); t.output(expected = Some(expected)); t.verify(); t.finish()
          info(
            s"TYPED_TILE capacityBoundary=$bytes allRGBA32=true endExclusive=true macroMinimum=true highestWordWritten=true maxCounters=true exactStoredWords=true"
          )
        }
      }

    it should "initialize load words cleanly without overwriting resident or partial rows" in {
      simulate(model()) { d =>
        val t = new Driver(d)
        t.prepare(Vector(View("RGBA8", 64, 15, 0)), m = 0); t.begin()
        val value = BigInt("0123456789abcdef", 16)
        assert(!t.maintenance(0, true, value, fill = true)._4)
        val read = t.maintenance(0); assert(read._1 == value && read._2 && !read._3)
        assert(t.maintenance(0, true, 0, fill = true)._4);
        assert(t.maintenance(1, true, value, mask = 1, fill = true)._4)
        assert(!t.maintenance(1)._2); assert(!t.maintenance(0, true, BigInt(0xaa), mask = 1)._4)
        val changed = t.maintenance(0); assert(changed._1 == ((value & ~BigInt(255)) | 0xaa) && changed._3); t.finish()
        info("TYPED_TILE cleanFill=true noResidentOverwrite=true noPartialFill=true mutationDirty=true")
      }
    }
    it should "blend all36 resident formats with masked packed neighbors and changing constants before typed writes" in {
      simulate(model()) { d =>
        val t = new Driver(d); var quads = 0
        for ((group, index) <- names.grouped(4).zipWithIndex) {
          var offset = 64
          val views = group.zipWithIndex.map { case (name, i) =>
            val v = View(name, offset, Vector(15, 5, 10, 8)(i)); offset += 64 * 4 * format(name).bytes; v
          }.toVector
          t.prepare(views); t.begin()
          for (n <- 0 until 2) {
            val s = TypedBlendReference.State(
              11,
              12,
              4,
              5,
              (index + n) % 5,
              (index + 2 * n) % 5,
              Vector(0.2 + n * 0.3, 0.4, 0.6, 0.8).map(fp)
            )
            val expected = t.packet(0, blend = Some(s)); t.submit(); d.io.in.bits.blend.enable.poke(false.B);
            t.output(expected = Some(expected)); quads += 1
          }
          t.verify(); t.finish()
        }
        info(
          s"TYPED_TILE_BLEND formats=36 groups=9 quads=$quads sampleMode=4x perSampleDestination=true maskedPackedNeighbors=true changingConstants=true integerBypass=true halfAndFloat=true sRGBLinear=true snapshots=true"
        )
      }
    }
    it should "drain cancelled blend arithmetic and cold gathers without partial writes then reject invalid blend state" in {
      simulate(model()) { d =>
        val t = new Driver(d); val s = TypedBlendReference.State(11, 12, 13, 14)
        t.prepare(Vector(View("RGB32F", 64, 7)), m = 0); t.begin(); t.packet(0, blend = Some(s)); t.submit()
        // Streaming work can finish before the serial profile's old delay.
        // Cancel an owned operation, before an immutable result is offered.
        for (_ <- 0 until (if (parallelLanes) 20 else 80)) t.tick()
        d.io.out.valid.expect(false.B); d.io.cancel.poke(true.B); t.tick(); d.io.cancel.poke(false.B)
        t.output(4, Some((0, 0, 0, 0))); t.finish(4, true)
        t.prepare(Vector(View("RGB32F", 64, 7, 0)), m = 0); t.begin(); t.blockRefill = true;
        t.packet(0, blend = Some(s)); t.submit()
        t.until(d.io.refill.valid.peek().litToBoolean); val held = d.io.refill.bits.peek().litValue;
        d.io.cancel.poke(true.B); t.tick(); d.io.cancel.poke(false.B)
        for (_ <- 0 until 5) {
          t.tick(); assert(d.io.refill.bits.peek().litValue == held); d.io.completion.valid.expect(false.B)
        }
        t.blockRefill = false; t.output(4, Some((0, 0, 0, 0))); t.finish(4, true)
        t.prepare(Vector(View("RGB32F", 64, 7, 0)), m = 0); t.begin(); t.refillFault = true;
        t.packet(0, blend = Some(s)); t.submit(); t.output(3, Some((0, 0, 0, 0))); t.finish(3, true);
        t.refillFault = false
        t.prepare(Vector(View("RGBA8", 64)), m = 0); t.begin(); t.packet(0, blend = Some(s));
        d.io.in.bits.blend.equationRGB.poke(7.U); t.submit(); t.output(6, Some((0, 0, 0, 0))); t.finish(6, true)
        t.prepare(Vector(View("RGB32F", 64, 7, 0)), m = 0); t.begin(); val expected = t.packet(0, blend = Some(s));
        t.submit(); t.output(expected = Some(expected)); t.verify(); t.finish()
        info(
          "TYPED_TILE_BLEND arithmeticCancel=true coldGatherCancel=true refillFault=true zeroPrefixWrites=true invalidStateBeforeWrites=true loadGather=true healthyReuse=true"
        )
      }
    }

    for (macros <- if (parallelLanes) Seq(false, true) else Seq(false))
      it should s"measure matched resident typed quad streams with exact stored outputs macros=$macros" in {
        simulate(model(macros = macros)) { d =>
          val t = new Driver(d)
          val mrt = Vector(View("RGBA8", 64), View("RGB8", 2048), View("RGBA16F", 4096), View("SRGB8_ALPHA8", 8192))
          for (
            (name, views, mode, blended) <- Seq(
              ("rgba8", Vector(View("RGBA8", 64)), 0, false),
              ("mixed-mrt", mrt, 2, false),
              ("blended-mrt", mrt, 0, true)
            )
          ) {
            t.prepare(views, m = mode); t.begin(); val first = t.cycle; var samples = 0; var words = 0
            val blend = if (blended) Some(TypedBlendReference.State(11, 12, 13, 14)) else None
            for (i <- 0 until 32) {
              val expected = t.packet((i % 4) * 2, allVisible = true, blend = blend)
              samples += expected._4; words += expected._1; t.submit(); t.output(expected = Some(expected))
            }
            val cycles = t.cycle - first; t.verify(); t.finish()
            info(
              s"TYPED_PIXEL_RESIDENT parallel=$parallelLanes macros=$macros profile=$name quads=32 samples=$samples wordWrites=$words cycles=$cycles heldCompletionClocks=3 exactImage=true"
            )
          }
        }
      }

  } // ordinary-store regression suite

  if (advancedBlend) {
    it should "admit internal advanced state only at explicitly enabled tile owners" in {
      simulate(new AdvancedTileBlendAdmission) { d =>
        zero(d.io)
        val s = d.io.state; s.version.poke(3.U)
        val valid = BigInt(1) | (BigInt(5) << 23) | (BigInt(1) << 27) | (BigInt(14) << 28)
        s.buffers(0).poke(valid.U); d.clock.step()
        d.io.ordinaryInvalid.expect(true.B); d.io.advancedInvalid.expect(false.B)
        d.io.nativeVersion1.expect(false.B); d.io.nativeVersion2.expect(false.B)
        d.io.ordinarySelectedInvalid.expect(true.B); d.io.advancedSelectedInvalid.expect(false.B)
        d.io.ordinaryMask.expect(15.U); d.io.advancedMask.expect(5.U)
        for (
          bad <- Seq(valid | (BigInt(1) << 1), (valid & ~(BigInt(15) << 28)) | (BigInt(15) << 28), valid & ~BigInt(1))
        ) {
          s.buffers(0).poke(bad.U); d.clock.step(); d.io.advancedInvalid.expect(true.B)
        }
        s.buffers(0).poke(valid.U); s.version.poke(2.U); d.clock.step()
        d.io.ordinaryInvalid.expect(true.B); d.io.advancedInvalid.expect(true.B)
        zero(s); s.version.poke(3.U); d.clock.step()
        d.io.ordinaryInvalid.expect(true.B); d.io.nativeVersion1.expect(false.B); d.io.nativeVersion2.expect(false.B)
      }
    }
    it should "store all advanced equations through typed MRT sample read-modify-write with immutable state" in {
      simulate(model()) { d =>
        val t = new Driver(d); t.timeout = 100000
        val views = Vector(
          View("RGBA8", 64, 15),
          View("SRGB8_ALPHA8", 2048, 5),
          View("RGBA16F", 4096, 10),
          View("RGBA32F", 8192, 15)
        )
        t.prepare(views, m = 2); t.begin()
        // Give sample 2 a different destination from sample 0, retaining the
        // two uncovered sample records and packed neighbours byte-for-byte.
        for (v <- views) {
          val f = format(v.name); val a = v.offset + 2 * f.bytes
          val initial = encode(v.name, Vector(fp(0.375), fp(0.125), fp(0.25), fp(0.75)))._1
          for (n <- 0 until f.bytes) t.model(a + n) = ((initial >> (8 * n)) & 255).toInt
          for (w <- a / 8 to (a + f.bytes - 1) / 8) {
            t.maintenance(w, write = true, data = t.word(w)); t.touchedWords += w
          }
        }
        def verifyPixel(): Unit = for (v <- views; w <- v.offset / 8 until (v.offset + 4 * format(v.name).bytes) / 8) {
          val got = t.maintenance(w);
          assert(got._2 && !got._4 && got._1 == t.word(w), s"sample/neighbour mismatch format=${v.name} word=$w")
        }
        val source = Vector(fp(0.125), fp(0.375), fp(0.25), fp(0.5))
        def packet(
            equations: Vector[Int],
            ordinary: Boolean = false,
            rawSources: Option[Vector[Vector[BigInt]]] = None
        ): Unit = {
          val sources = rawSources.getOrElse(Vector.fill(4)(source))
          val b = d.io.in.bits; zero(b); val q = b.quad; t.identity(q.identity)
          q.sequence.poke(17.U); q.primitiveId.poke(23.U); q.instanceId.poke(29.U)
          q.colorSlots.poke(4.U); q.sampleMode.poke(2.U); b.blend.version.poke(TypedBlendState.advancedIndexedVersion.U)
          for (l <- 0 until 4) {
            val r = q.lanes(l); r.x.poke((l % 2).S); r.y.poke((l / 2).S)
            r.helper.poke((l != 0).B); r.coverageMask.poke((if (l == 0) 5 else 0).U)
            r.colorMask.poke((if (l == 0) 15 else 0).U); b.samples(l).poke((if (l == 0) 5 else 0).U)
            for (c <- 0 until 4) r.colors(c).zip(sources(c)).foreach { case (a, v) => a.poke(v.U) }
          }
          for ((v, c) <- views.zipWithIndex) {
            q.colorTypes(c).poke(0.U)
            val isOrdinary = ordinary && c == 1
            // Independent indexed masks intersect with attachment masks.
            val indexedMask = if (c == 3) 11 else 15
            val control =
              if (isOrdinary) BigInt(1) | (BigInt(1) << 1) | (BigInt(1) << 9)
              else
                BigInt(1) | (BigInt(1) << 27) | (BigInt(equations(c)) << 28)
            b.blend.buffers(c).poke((control | (BigInt(indexedMask) << 23)).U)
            val f = format(v.name)
            for (sample <- Seq(0, 2)) {
              val a = v.offset + sample * f.bytes
              val old = (0 until f.bytes).foldLeft(BigInt(0))((x, n) => x | (BigInt(t.model(a + n)) << (8 * n)))
              val dst = TypedBlendReference.decode(v.name, old).map(x => value(x).toFloat)
              val values = sources(c)
              val effective = if (v.name.endsWith("F")) values else values.map(TypedBlendReference.clamp)
              val src = effective.map(x => value(x).toFloat)
              val out =
                if (isOrdinary) values
                else if (equations(c) < 11)
                  TypedAdvancedColorBlendReference.expected(src, dst, equations(c))
                else
                  TypedAdvancedHslBlendReference.expected(src, dst, equations(c) - 11)
              val (encoded, mask) = encode(v.name, out, v.mask & indexedMask)
              val next = (old & ~mask) | (encoded & mask)
              for (n <- 0 until f.bytes) t.model(a + n) = ((next >> (8 * n)) & 255).toInt
              for (w <- a / 8 to (a + f.bytes - 1) / 8) t.touchedWords += w
            }
          }
        }
        // At most eight blends are serialized in this fixture. Each has
        // fewer than 128 arithmetic steps; divide/sqrt are bounded below 64
        // clocks per operation. 100k includes those steps, codec and ownership
        // overhead, independently of the ordinary store's 10k budget.
        val latencies = mutable.ArrayBuffer.empty[Int]
        // Every format observes all fifteen equations; repeated writes verify
        // that each sample uses its own latest destination rather than clear.
        for (eq <- 0 until 15) {
          packet(Vector.tabulate(4)(c => (eq + c) % 15)); t.submit(); val accepted = t.cycle; zero(d.io.in.bits)
          if (eq == 0) {
            d.io.end.valid.poke(true.B); d.io.end.bits.poke(true.B)
            for (_ <- 0 until 80) { d.io.end.ready.expect(false.B); t.tick() }
            d.io.end.valid.poke(false.B)
          }
          t.until(d.io.out.valid.peek().litToBoolean); latencies += t.cycle - accepted
          t.output(expected = Some((10, 352, 8, 2))); t.verify(); verifyPixel()
        }
        packet(Vector(4, 0, 8, 14), ordinary = true); t.submit(); zero(d.io.in.bits)
        t.output(expected = Some((10, 352, 8, 2))); t.verify(); verifyPixel()
        val high = Vector(-0.25, 1.25, 0.5, 1.5).map(fp)
        val negative = Vector(-0.25, -0.5, -1.0, -0.5).map(fp)
        val nan = Vector.fill(4)(BigInt("7fc01234", 16))
        val edges =
          Seq(Vector.fill(4)(high), Vector.fill(4)(negative), Vector.tabulate(4)(c => if (c < 2) nan else high))
        for (sources <- edges) {
          packet(Vector.fill(4)(0), rawSources = Some(sources)); t.submit(); zero(d.io.in.bits)
          t.output(expected = Some((10, 352, 8, 2))); t.verify(); verifyPixel()
        }
        t.finish()
        info(
          s"ADVANCED_TYPED_TILE equations=15 formats=RGBA8,sRGB,RGBA16F,RGBA32F MRT=4 samples=4 selected=0,2 masks=true independentOrdinary=true destinationRMW=true heldImmutable=true sourceClampEdges=3 floatUnclamped=true minCycles=${latencies.min} maxCycles=${latencies.max}"
        )
      }
    }

    it should "reject advanced formats and state before writes and drain cancellation or refill faults before healthy reuse" in {
      simulate(model()) { d =>
        val t = new Driver(d)
        val source = Vector(fp(0.125), fp(0.375), fp(0.25), fp(0.5))
        def packet(eq: Int = 8): Unit = {
          val b = d.io.in.bits; zero(b); val q = b.quad; t.identity(q.identity); q.colorSlots.poke(t.views.size.U);
          q.sampleMode.poke(t.mode.U)
          b.blend.version.poke(TypedBlendState.advancedIndexedVersion.U)
          for ((v, c) <- t.views.zipWithIndex) {
            q.colorTypes(c).poke(format(v.name).kind.U)
            b.blend.buffers(c).poke((BigInt(1) | (BigInt(15) << 23) | (BigInt(1) << 27) | (BigInt(eq) << 28)).U)
          }
          for (l <- 0 until 4) {
            val r = q.lanes(l); r.x.poke((l % 2).S); r.y.poke((l / 2).S)
            r.helper.poke((l != 0).B); r.coverageMask.poke((if (l == 0) 1 else 0).U)
            r.colorMask.poke((if (l == 0) (1 << t.views.size) - 1 else 0).U)
            b.samples(l).poke((if (l == 0) 1 else 0).U)
            for (c <- t.views.indices) r.colors(c).zip(source).foreach { case (a, v) => a.poke(v.U) }
          }
        }
        def reject(views: Vector[View], alter: () => Unit = () => ()): Unit = {
          t.prepare(views, m = 0); t.begin(); packet(); alter(); t.submit(); zero(d.io.in.bits)
          t.output(6, Some((0, 0, 0, 0))); t.finish(6, true)
        }
        val rgba = Vector(View("RGBA8", 64))
        reject(Vector(View("RGBA8", 64), View("RGBA8UI", 2048)))
        reject(
          rgba,
          () =>
            d.io.in.bits.blend
              .buffers(0)
              .poke((BigInt(1) | (BigInt(15) << 23) | (BigInt(1) << 27) | (BigInt(15) << 28)).U)
        )
        reject(
          rgba,
          () =>
            d.io.in.bits.blend
              .buffers(0)
              .poke((BigInt(1) | (BigInt(15) << 23) | (BigInt(1) << 27) | (BigInt(1) << 1)).U)
        )
        // Version 2 still reserves all high control bits.
        reject(rgba, () => d.io.in.bits.blend.version.poke(2.U))
        // A cold destination gather has an irrevocable refill offer.
        t.prepare(Vector(View("RGB32F", 64, 15, 0)), m = 0); t.begin(); t.blockRefill = true
        packet(); t.submit(); t.until(d.io.refill.valid.peek().litToBoolean)
        d.io.cancel.poke(true.B); t.tick(); d.io.cancel.poke(false.B)
        for (_ <- 0 until 5) { t.tick(); d.io.completion.valid.expect(false.B) }
        t.blockRefill = false; t.output(4, Some((0, 0, 0, 0))); t.finish(4, true)
        t.prepare(Vector(View("RGB32F", 64, 15, 0)), m = 0); t.begin(); t.refillFault = true
        packet(); t.submit(); t.output(3, Some((0, 0, 0, 0))); t.finish(3, true); t.refillFault = false
        // Cancel while FP32 blend work is outstanding. No sample may be
        // committed after cancellation; the next tile must still run normally.
        t.prepare(rgba, m = 0); t.begin(); packet(); t.submit(); for (_ <- 0 until 80) t.tick()
        d.io.cancel.poke(true.B); t.tick(); d.io.cancel.poke(false.B)
        t.output(4, Some((0, 0, 0, 0))); t.finish(4, true)
        t.prepare(rgba, m = 0); t.begin(); packet(eq = 0); t.submit(); t.output()
        val dst = TypedBlendReference.decode("RGBA8", encode("RGBA8", rgba.head.clear)._1).map(x => value(x).toFloat)
        val want = TypedAdvancedColorBlendReference.expected(source.map(x => value(x).toFloat), dst, 0)
        val packed = encode("RGBA8", want)._1
        val got = t.maintenance(8); assert((got._1 & 0xffffffffL) == packed && got._2 && got._3 && !got._4)
        t.finish()
        info(
          "ADVANCED_TYPED_TILE_RECOVERY integerMRTRejectedBeforeWrites=true invalidEquation=true version2Reserved=true cancelledRefillDrained=true arithmeticCancel=true refillFault=true healthyReuse=true"
        )
      }
    }
  }

}

class ParallelTypedTileColorStoreSpec extends TypedTileColorStoreSpec {
  override protected def parallelLanes: Boolean = true
}

class EightPortTypedTileColorStoreSpec extends ParallelTypedTileColorStoreSpec {
  override protected def wordPorts: Int = 8
}

class AdvancedTypedTileColorStoreSpec extends TypedTileColorStoreSpec {
  override protected def advancedBlend: Boolean = true
}

class AdvancedParallelTypedTileColorStoreSpec extends AdvancedTypedTileColorStoreSpec {
  override protected def parallelLanes: Boolean = true
}
class AdvancedEightPortTypedTileColorStoreSpec extends AdvancedParallelTypedTileColorStoreSpec {
  override protected def wordPorts: Int = 8
}
