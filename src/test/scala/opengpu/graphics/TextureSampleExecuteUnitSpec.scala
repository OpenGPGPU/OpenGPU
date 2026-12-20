package opengpu.graphics

import chisel3._
import opengpu.config.GpuConfig
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec

class TextureSampleExecuteUnitSpec extends AnyFlatSpec {
  import WindowRecordTest._
  import NativeTextureFetchTestData._
  private val all = BigInt(15); private val previous = (0 until 4).map(n => BigInt(0xabc00000L + n))
  private def fp(f: Float): BigInt = BigInt(java.lang.Float.floatToRawIntBits(f).toLong & 0xffffffffL)
  private def instruction(
      vector: Boolean,
      param: Boolean,
      field: Int,
      integer: Boolean = false,
      query: Boolean = false,
      ms: Boolean = false,
      gather: Boolean = false,
      select: Boolean = false
  ): BigInt = {
    val shift = if (vector) 26 else 25; val vm = if (vector) BigInt(1) << 25 else BigInt(0)
    (BigInt(
      if (select) SixStageTextureResources.arraySelectFunction
      else if (gather) 28
      else if (ms) 29
      else if (param) 3
      else if (query) 6
      else if (integer) 5
      else 4
    ) << shift) | vm | (BigInt(6) << 20) | (BigInt(5) << 15) | (BigInt(field) << 12) |
      (if (param) BigInt(0) else BigInt(10) << 7) | (if (vector) 0x2b else 0x0b)
  }
  private class Driver(val d: NativeShaderTextureUnit) {
    val lanes = d.io.vectorIn.bits.issued.vs1Data.length
    private val all = (BigInt(1) << lanes) - 1; private val previous = (0 until lanes).map(n => BigInt(0xabc00000L + n))
    zero(d.io); d.reset.poke(true.B); d.clock.step(); d.reset.poke(false.B)
    val memory = new Memory(
      d.io.memoryRequest.bits,
      d.io.memoryResponse.bits,
      d.io.memoryRequest.valid,
      d.io.memoryRequest.ready,
      d.io.memoryResponse.valid,
      d.io.memoryResponse.ready
    )
    memory.beforeRequest = r => assert(!r.write && r.tag < 2 && r.address % 64 == 0 && r.mask == (BigInt(1) << 64) - 1)
    var warp = 1; var checks = 0; var before = 0
    def tick(): Unit = { memory.drive(); memory.capture(); d.clock.step() }
    def until(p: => Boolean): Unit = {
      var n = 0; while (!p && n < 30000) { tick(); n += 1 };
      assert(p, s"floating execution stalled: ${memory.seen.takeRight(8)}")
    }
    var resourceVersion = 1
    def context(): Unit = {
      d.io.resources.version.poke(resourceVersion.U); d.io.resources.address.poke(root.U); identity(d.io.identity)
    }
    def put(a: BigInt, v: BigInt): Unit = memory.putWord(a, v)
    def byte(a: BigInt, v: Int): Unit = { memory.bytes(a) = v }
    def clear(): Unit = {
      d.io.busy.expect(false.B); d.io.clearParameters.poke(true.B); tick(); d.io.clearParameters.poke(false.B)
    }
    def issue(
        vector: Boolean,
        param: Boolean,
        field: Int,
        left: Seq[BigInt],
        right: Seq[BigInt],
        mask: BigInt = all,
        integer: Boolean = false,
        query: Boolean = false,
        ms: Boolean = false,
        gather: Boolean = false,
        select: Boolean = false
    ): Unit = {
      context(); before = memory.seen.size
      if (vector) {
        zero(d.io.vectorIn.bits); val q = d.io.vectorIn.bits
        q.issued.decode.instruction.poke(instruction(true, param, field, integer, query, ms, gather, select).U);
        q.issued.decode.warpId.poke(warp.U)
        q.issued.decode.pc.poke(0x200.U); q.issued.decode.activeMask.poke(all.U); q.executionMask.poke(mask.U)
        q.issued.vs1Data.zip(left).foreach { case (a, b) => a.poke(b.U) };
        q.issued.vs2Data.zip(right).foreach { case (a, b) => a.poke(b.U) }
        q.issued.oldVdData.zip(previous).foreach { case (a, b) => a.poke(b.U) }
        d.io.vectorIn.valid.poke(true.B); until(d.io.vectorIn.ready.peek().litToBoolean); tick();
        d.io.vectorIn.valid.poke(false.B); zero(q)
      } else {
        zero(d.io.in.bits); val q = d.io.in.bits
        q.decode.instruction.poke(instruction(false, param, field, integer, query, ms, gather, select).U);
        q.decode.warpId.poke(warp.U); q.decode.pc.poke(0x200.U); q.decode.activeMask.poke(all.U)
        q.rs1Data.poke(left.head.U); q.rs2Data.poke(right.head.U)
        d.io.in.valid.poke(true.B); until(d.io.in.ready.peek().litToBoolean); tick(); d.io.in.valid.poke(false.B);
        zero(q)
      }
      zero(d.io.resources); zero(d.io.identity)
    }
    def retire(
        vector: Boolean,
        param: Boolean,
        expected: Seq[BigInt],
        fault: Boolean = false,
        faultAddress: Option[BigInt] = None
    ): Unit = {
      until(if (vector) d.io.vectorCommit.valid.peek().litToBoolean else d.io.commit.valid.peek().litToBoolean)
      if (vector) {
        val q = d.io.vectorCommit.bits; q.writeback.warpId.expect(warp.U);
        q.writeback.vd.expect((if (param) 0 else 10).U)
        q.writesVd.expect((!param && !fault).B); q.writesScalar.expect(param.B); q.scalarData.expect(0.U)
        q.writeback.data.zip(expected).foreach { case (a, b) => a.expect(b.U) }
      } else {
        val q = d.io.commit.bits; q.warpId.expect(warp.U); q.rd.expect((if (param) 0 else 10).U);
        q.writeRd.expect((param || !fault).B); q.data.expect(expected.head.U)
      }
      faultAddress.foreach(a => d.io.faultAddress.expect(a.U))
      d.io.responseFault.expect(fault.B); assert(memory.pending.isEmpty && memory.reply.isEmpty)
      val held = if (vector) d.io.vectorCommit.bits.peek().litValue else d.io.commit.bits.peek().litValue
      d.io.cancel.poke(true.B); d.io.invalidate.poke(true.B)
      for (_ <- 0 until 3) {
        tick();
        assert((if (vector) d.io.vectorCommit.bits.peek().litValue else d.io.commit.bits.peek().litValue) == held)
      }
      if (vector) d.io.vectorCommit.ready.poke(true.B) else d.io.commit.ready.poke(true.B)
      tick(); d.io.vectorCommit.ready.poke(false.B); d.io.commit.ready.poke(false.B); d.io.cancel.poke(false.B);
      d.io.invalidate.poke(false.B)
      d.io.busy.expect(false.B); checks += 1
    }
    def parameters(
        words: Seq[BigInt],
        vector: Boolean = true,
        mask: BigInt = all,
        pairs: Seq[Int] = 0 until 8
    ): Unit = {
      for (pair <- pairs) {
        val start = memory.seen.size;
        issue(vector, true, pair, Seq.fill(lanes)(words(2 * pair)), Seq.fill(lanes)(words(2 * pair + 1)), mask)
        retire(vector, true, Seq.fill(lanes)(BigInt(0)));
        assert(memory.seen.size == start, "parameter writes must remain on chip")
      }
    }
    def sample(
        c: Int = 0,
        vector: Boolean = false,
        mask: BigInt = all,
        units: Seq[BigInt] = Seq.fill(lanes)(BigInt(0)),
        control: Int = 1
    ): Unit =
      issue(vector, false, c, units, Seq.fill(lanes)(BigInt(control)), mask)
  }
  private def installMS(
      put: (BigInt, BigInt) => Unit,
      byte: (BigInt, Int) => Unit,
      unit: Int,
      format: Int,
      values: Seq[BigInt],
      stage: Int,
      interleaved: Boolean
  ): Unit = {
    val f = ImageFormatReference.format(ImageFormatReference.names(format)); val bytes = f.bytes
    val width = 2; val height = 2; val samples = values.size
    val pixelBytes = if (interleaved) samples * bytes else bytes
    val row = width * pixelBytes + 5
    val samplePitch = if (interleaved) 0 else 64
    val sampleStep = if (interleaved) bytes else samplePitch
    val base = BigInt(0x20000) + unit * 4096; val data = base + 60; val id = defaultIdentity
    words(
      put,
      bindings + unit * 64,
      Seq[BigInt](BigInt("47584201", 16), 64, 1) ++ id ++ Seq[BigInt](stage, unit, unit, unit, f.kind, 6),
      16
    )
    val image = Array.fill[BigInt](32)(0)
    for (
      (w, v) <- Seq[(Int, BigInt)](
        0 -> BigInt("47584901", 16),
        1 -> BigInt(128),
        2 -> BigInt(1),
        3 -> id(0),
        4 -> id(1),
        5 -> id(2),
        6 -> BigInt(unit),
        7 -> BigInt(6),
        8 -> BigInt(format),
        11 -> BigInt(width),
        12 -> BigInt(height),
        13 -> BigInt(1),
        14 -> BigInt(1),
        15 -> base,
        16 -> (base + 4096),
        18 -> BigInt(1),
        19 -> (levels + unit * 128),
        20 -> (levels + (unit + 1) * 128)
      )
    ) image(w) = v
    words(put, images + unit * 128, image.toSeq, 32)
    val level = Array.fill[BigInt](32)(0)
    for (
      (w, v) <- Seq[(Int, BigInt)](
        0 -> BigInt("47584c01", 16),
        1 -> BigInt(128),
        2 -> BigInt(1),
        3 -> id(0),
        4 -> id(1),
        5 -> id(2),
        7 -> BigInt(6),
        8 -> BigInt(0),
        9 -> base,
        10 -> (base + 4096),
        12 -> data,
        13 -> BigInt(width),
        14 -> BigInt(height),
        15 -> BigInt(1),
        16 -> BigInt(1),
        17 -> BigInt(row),
        23 -> BigInt(0),
        24 -> BigInt(bytes),
        30 -> BigInt(samples),
        31 -> BigInt(samplePitch)
      )
    ) level(w) = v
    words(put, levels + unit * 128, level.toSeq, 32)
    words(
      put,
      samplers + unit * 64,
      Seq[BigInt](BigInt("47585301", 16), BigInt(64), BigInt(1)) ++ id ++
        Seq[BigInt](
          BigInt(unit),
          BigInt(0),
          BigInt(0),
          BigInt(0),
          BigInt(0),
          BigInt(0),
          BigInt(0),
          BigInt("41700000", 16),
          BigInt(0),
          BigInt(3)
        ),
      16
    )
    for ((value, s) <- values.zipWithIndex; n <- 0 until bytes)
      byte(data + s * sampleStep + row + pixelBytes + n, ((value >> (8 * n)) & 255).toInt)
  }
  it should "authorize ordinary sampler arrays through their immutable GXR1 bindings" in {
    simulate(
      new NativeShaderTextureUnit(
        GpuConfig(lanes = 4, warps = 2),
        stage = 1,
        groupedTexture = true,
        directSamplerArrays = true
      )
    ) { d =>
      val t = new Driver(d); roots(t.put, stage = 1); t.clear()
      install(t.put, t.byte, 16, 3, stage = 1)
      val last = install(t.put, t.byte, 31, 3, stage = 1)
      boundaryBindingTable(t.put, t.memory.word)
      val descriptor = BigInt(16 | (16 << 7))
      def selectScalar(index: BigInt, range: BigInt, expected: BigInt, fault: Boolean, reads: Seq[BigInt]): Unit = {
        t.issue(false, false, 0, Seq(index), Seq(range), select = true)
        t.retire(false, false, Seq(expected), fault)
        assert(t.memory.seen.drop(t.before).map(_.address).toSeq == reads)
      }
      val rootReads = Seq(root, root + 64)
      selectScalar(0, descriptor, 16, false, rootReads :+ (boundaryBindings + 16 * 64))
      selectScalar(1, descriptor, 0, true, rootReads :+ (boundaryBindings + 17 * 64))
      selectScalar(16, descriptor, 0, true, Seq.empty)
      selectScalar(BigInt("ffffffff", 16), descriptor, 0, true, Seq.empty)
      selectScalar(0, descriptor + 1, 0, true, Seq.empty)
      selectScalar(0, BigInt(14 | (17 << 7)), 0, true, Seq.empty)
      t.issue(true, false, 0, Seq[BigInt](15, 0, 15, 0), Seq.fill(4)(descriptor), mask = 5, select = true)
      t.retire(true, false, Seq(BigInt(31), previous(1), BigInt(31), previous(3)))
      assert(t.memory.seen.drop(t.before).map(_.address).toSeq == rootReads :+ (boundaryBindings + 31 * 64))
      t.issue(true, false, 0, Seq[BigInt](0, 15, 0, 15), Seq.fill(4)(descriptor), select = true)
      t.retire(true, false, Seq.fill(4)(BigInt(0)), fault = true)
      assert(t.memory.seen.size == t.before)
      selectScalar(15, descriptor, 31, false, rootReads :+ (boundaryBindings + 31 * 64))
      t.parameters(Seq[BigInt](1, 1) ++ Seq.fill(14)(BigInt(0)))
      t.issue(false, false, 0, Seq[BigInt](31), Seq[BigInt](0), integer = true)
      t.retire(false, false, Seq(last.expected(0)))
    }
  }
  it should "sample, fetch and query a compute-stage native texture" in {
    simulate(new NativeShaderTextureUnit(GpuConfig(lanes = 4, warps = 2), stage = 2)) { d =>
      val t = new Driver(d); roots(t.put, stage = 2); t.clear()
      val view = install(t.put, t.byte, 15, 3, stage = 2)
      for (mode <- Seq("sample", "integer", "size")) {
        t.parameters(
          (if (mode == "sample") Seq(fp(0.75f), fp(0.75f)) else Seq[BigInt](1, 1)) ++ Seq.fill(14)(BigInt(0))
        )
        t.issue(
          false,
          false,
          0,
          Seq.fill(4)(BigInt(15)),
          Seq.fill(4)(if (mode == "sample") BigInt(1) else BigInt(0)),
          integer = mode == "integer",
          query = mode == "size"
        )
        t.retire(false, false, Seq(if (mode == "size") BigInt(2) else view.expected(0)))
      }
    }
  }
  for (stage <- 0 to 1)
    it should s"admit all 32 resident bindings and reject root capacity overflow before selected reads stage=$stage" in {
      simulate(new NativeShaderTextureUnit(GpuConfig(lanes = 4, warps = 2), stage)) { d =>
        val t = new Driver(d); roots(t.put, stage); t.clear()
        val values =
          (0 until 32).map(u => install(t.put, t.byte, u, 3, stage = stage, raw = BigInt(0xff102030L) + u * 0x10101))
        boundaryBindingTable(t.put, a => t.memory.word(a))
        // Exercise the three separate root-admission paths at native retirement.
        for (mode <- Seq("sample", "integer", "size")) {
          t.parameters(
            (if (mode == "sample") Seq(fp(0.75f), fp(0.75f)) else Seq[BigInt](1, 1)) ++ Seq.fill(14)(BigInt(0))
          )
          def access(unit: BigInt, invalid: Boolean = false): Unit = {
            val before = t.memory.seen.size
            t.issue(
              false,
              false,
              0,
              Seq.fill(4)(unit),
              Seq.fill(4)(if (mode == "sample") BigInt(1) else BigInt(0)),
              integer = mode == "integer",
              query = mode == "size"
            )
            t.retire(
              false,
              false,
              Seq(if (invalid) BigInt(0) else if (mode == "size") BigInt(2) else values(unit.toInt).expected(0)),
              fault = invalid
            )
            val reads = t.memory.seen.drop(before).map(_.address)
            if (invalid)
              assert(reads.toSet == Set(root, root + 64), s"$mode bad capacity escaped root admission: $reads")
            else {
              assert(reads.contains(boundaryBindings + unit * 64), s"$mode selected a different binding")
              if (mode == "size")
                assert(!reads.exists(a => (a >= samplers && a < samplers + 2048) || (a >= 0x20000 && a < 0x40000)))
            }
          }
          for (u <- 0 until 32) access(u)
          for (unit <- Seq(BigInt(32), BigInt("ffffffff", 16))) { access(unit, invalid = true); access(31) }
          // Count and table-span checks precede index narrowing and binding reads.
          for (
            (word, value) <- Seq(
              7 -> BigInt(0),
              7 -> BigInt(33),
              7 -> BigInt("ffffffff", 16),
              10 -> BigInt(0),
              9 -> BigInt("ffffffc0", 16),
              8 -> (boundaryBindings + 1)
            )
          ) {
            val old = t.memory.word(root + word * 4); t.put(root + word * 4, value)
            access(31, invalid = true); t.put(root + word * 4, old); access(31)
          }
          // A valid, aligned limit can still truncate the final advertised slot.
          t.put(root + 9 * 4, BigInt("ffffffc0", 16)); t.put(root + 10 * 4, 0)
          access(31, invalid = true)
          t.put(root + 9 * 4, 0); t.put(root + 10 * 4, 1); access(31)
        }
      }
    }
  for (stage <- 0 to 1)
    it should s"capture scalar and vector operands on chip and sample every format through native credits stage=$stage" in {
      simulate(new NativeShaderTextureUnit(GpuConfig(lanes = 4, warps = 2), stage)) { d =>
        val t = new Driver(d); roots(t.put, stage); t.clear()
        var samples = 0
        for (format <- 0 until 64) {
          t.warp = format % 2
          val v = install(t.put, t.byte, 0, format, 0, stage, swizzle = Seq(3, 2, 5, 0));
          val width = if (format >= 54) 7 else 2; val height = if (format >= 54) 5 else 2
          val words = Seq(fp(1.5f / width), fp(1.5f / height)) ++ Seq.fill(14)(BigInt(0))
          t.parameters(words, vector = format % 2 == 0)
          for (c <- 0 until 4) {
            t.sample(c); t.retire(false, false, Seq(v.expected(c))); samples += 1
            t.sample(c, vector = true, mask = 5);
            t.retire(true, false, (0 until 4).map(l => if (l == 0 || l == 2) v.expected(c) else previous(l)));
            samples += 1
          }
        }
        assert(samples == 512)
        info(
          s"NATIVE_FLOAT_OPERANDS stage=$stage formats64=true components4=true samples=$samples scalarVectorParameterWrites=true scalarVectorSamples=true maskedInactiveOldVd=true onChipPairs8=true noParameterMemoryReads=true warpBanks2=true taskReset=true physicalCredits2=true immutableRetirement=true"
        )
      }
    }
  for (lanes <- Seq(8, 16))
    it should s"derive helper groups and high active lanes from the shader lane count lanes=$lanes" in {
      simulate(new NativeShaderTextureUnit(GpuConfig(lanes = lanes, warps = 2), stage = 1)) { d =>
        val t = new Driver(d); roots(t.put, stage = 1); t.clear()
        val views = (0 until lanes / 4).map { g =>
          val v = install(t.put, t.byte, g, 3, 0, 1, raw = BigInt(0x12345679L) + g * BigInt(0x11111111L))
          t.put(samplers + g * 64 + 7 * 4, 1); v
        }
        val coordinates = (0 until lanes).map { l =>
          val step = if ((l / 4) % 2 == 0) 0.75f else 0.25f
          (fp(if (l % 2 == 0) 0.5f - step else 0.5f), fp(if (l % 4 < 2) 0.5f - step else 0.5f))
        }
        t.issue(true, true, 0, coordinates.map(_._1), coordinates.map(_._2), (BigInt(1) << lanes) - 1)
        t.retire(true, true, Seq.fill(lanes)(BigInt(0)))
        t.parameters(Seq.fill(16)(BigInt(0)), pairs = 1 until 8)
        val selected = (0 until lanes / 4).foldLeft(BigInt(0))((m, g) => m.setBit(g * 4 + 3))
        t.sample(vector = true, mask = selected, units = (0 until lanes).map(l => BigInt(l / 4)), control = 0)
        val expected = (0 until lanes).map { l =>
          if (!selected.testBit(l)) BigInt(0xabc00000L + l)
          else {
            val raw = views(l / 4).expected(0)
            if ((l / 4) % 2 == 0) fp(java.lang.Float.intBitsToFloat(raw.toInt) * 0.25f) else raw
          }
        }
        t.retire(true, false, expected)
        t.parameters(Seq[BigInt](1, 1) ++ Seq.fill(14)(BigInt(0)))
        t.issue(
          true,
          false,
          0,
          (0 until lanes).map(l => BigInt(l / 4)),
          Seq.fill(lanes)(BigInt(0)),
          mask = selected,
          integer = true
        )
        t.retire(
          true,
          false,
          (0 until lanes).map(l => if (selected.testBit(l)) views(l / 4).expected(0) else BigInt(0xabc00000L + l))
        )
        info(s"NATIVE_INTEGER_LANE_GROUPS lanes=$lanes highMaskBits=true perQuadBindings=true inactiveOldVd=true")
        info(
          s"NATIVE_FLOAT_LANE_GROUPS lanes=$lanes completeQuads=${lanes / 4} highMaskBits=true perQuadBindings=true independentGradientMinMag=true inactiveOldVd=true logicalVLENFromGpuConfig=true"
        )
      }
    }
  it should "retain explicit sampling for one shader lane and reject unavailable implicit helper groups before reads" in {
    simulate(new NativeShaderTextureUnit(GpuConfig(lanes = 1, warps = 2), stage = 1)) { d =>
      val t = new Driver(d); roots(t.put, stage = 1); val v = install(t.put, t.byte, 0, 3, 0, 1); t.clear()
      t.parameters(Seq(fp(0.75f), fp(0.75f)) ++ Seq.fill(14)(BigInt(0)))
      t.sample(); t.retire(false, false, Seq(v.expected(0)))
      t.sample(vector = true); t.retire(true, false, Seq(v.expected(0)))
      t.sample(vector = true, control = 0); t.retire(true, false, Seq(BigInt(0)), fault = true);
      assert(t.memory.seen.size == t.before)
      t.parameters(Seq[BigInt](1, 1) ++ Seq.fill(14)(BigInt(0)))
      for (vector <- Seq(false, true)) {
        t.issue(vector, false, 0, Seq(BigInt(0)), Seq(BigInt(0)), integer = true);
        t.retire(vector, false, Seq(v.expected(0)))
      }
      info("NATIVE_INTEGER_SINGLE_LANE scalarVector=true capturedCoordinates=true noHelperRequirement=true")
      info("NATIVE_FLOAT_SINGLE_LANE explicitScalarVector=true implicitUnavailableBeforeReads=true noSecondVLEN=true")
    }
  }
  for (stage <- 0 to 1)
    it should s"retain nonzero lambda gradient layer comparison offset and helper operand semantics stage=$stage" in {
      simulate(new NativeShaderTextureUnit(GpuConfig(lanes = 4, warps = 2), stage)) { d =>
        val t = new Driver(d); roots(t.put, stage); t.clear()
        def fresh(
            format: Int = 3,
            target: Int = 0,
            raw: BigInt = BigInt("fedcba98765432100123456789abcdef", 16)
        ): View = {
          t.memory.bytes.keysIterator.filter(a => a >= 0x20000 && a < 0x21000).toVector.foreach(t.memory.bytes.remove)
          install(t.put, t.byte, 0, format, target, stage, raw = raw)
        }
        val base = Seq(fp(0.5f), fp(0.5f)) ++ Seq.fill(14)(BigInt(0))
        var view = fresh()
        val scalar = java.lang.Float.intBitsToFloat(view.expected(0).toInt)
        val quarter = fp(scalar * 0.25f)
        t.put(samplers + 7 * 4, 1) // min LINEAR, mag NEAREST: lambda sign changes the sampled value.
        t.parameters(base.updated(5, fp(1f))); t.sample(); t.retire(false, false, Seq(quarter))
        for (word <- 7 to 12) {
          t.parameters(base.updated(word, fp(0.75f))); t.sample(control = 2)
          t.retire(false, false, Seq(if (word == 9 || word == 12) view.expected(0) else quarter))
        }
        def helper(bias: Float, step: Float): Unit = {
          val lo = fp(0.5f - step); val hi = fp(0.5f)
          t.issue(true, true, 0, Seq(lo, hi, lo, hi), Seq(lo, lo, hi, hi)); t.retire(true, true, Seq.fill(4)(BigInt(0)))
          t.parameters(base.updated(6, fp(bias)), pairs = 1 until 8)
          t.sample(vector = true, mask = 8, control = 0)
        }
        helper(0f, 0.75f); t.retire(true, false, previous.take(3) :+ (if (stage == 1) quarter else view.expected(0)))
        if (stage == 1) {
          helper(0f, 0.25f); t.retire(true, false, previous.take(3) :+ view.expected(0))
          helper(2f, 0.25f); t.retire(true, false, previous.take(3) :+ quarter)
        }
        for (target <- 0 to 3) {
          view = fresh(target = target)
          val coords = if (target == 2) Seq(fp(-0.5f), fp(-0.5f), fp(-1f)) else Seq.fill(3)(fp(0.75f))
          val words = coords ++ Seq(if (target == 1) fp(2f) else BigInt(0)) ++ Seq.fill(12)(BigInt(0))
          t.parameters(words); t.sample(); t.retire(false, false, Seq(view.expected(0)))
        }
        view = fresh(target = 3); t.put(samplers + 7 * 4, 1)
        val volume = Seq.fill(3)(fp(0.5f)) ++ Seq.fill(13)(BigInt(0))
        for (word <- Seq(9, 12)) {
          t.parameters(volume.updated(word, fp(0.75f))); t.sample(control = 2)
          t.retire(false, false, Seq(fp(java.lang.Float.intBitsToFloat(view.expected(0).toInt) * 0.125f)))
        }
        view = fresh()
        t.parameters((Seq(fp(0.75f), fp(0.75f)) ++ Seq.fill(14)(BigInt(0))).updated(13, BigInt(15)))
        t.sample(); t.retire(false, false, Seq(BigInt(0))) // signed -1 X offset selects the unpopulated adjacent texel.
        fresh(format = 49, raw = BigInt(0x7fff)); t.put(samplers + 14 * 4, 1)
        for (ref <- Seq(0f, 1f)) {
          t.parameters((Seq(fp(0.75f), fp(0.75f)) ++ Seq.fill(14)(BigInt(0))).updated(4, fp(ref)))
          t.sample(control = 5); t.retire(false, false, Seq(if (ref == 0f) fp(1f) else BigInt(0)))
        }
        info(
          s"NATIVE_FLOAT_OPERAND_SEMANTICS stage=$stage explicitLambdaSelectsMinFilter=true allGradientWords6=true unused2DZIgnored=true volumeZGradients2=true originalHelpers=true fragmentBiasBeforeClamps=true arrayLayer2=true cubeFace5=true signedIntegerOffset=true shadowReference=true"
        )
      }
    }
  for (stage <- 0 to 1)
    it should s"reject stale incomplete and late-lane operands while draining native sample cancellation stage=$stage" in {
      simulate(new NativeShaderTextureUnit(GpuConfig(lanes = 4, warps = 2), stage)) { d =>
        val t = new Driver(d); roots(t.put, stage); val v = install(t.put, t.byte, 0, 3, 0, stage)
        val words = Seq(fp(0.75f), fp(0.75f)) ++ Seq.fill(14)(BigInt(0))
        t.clear(); t.sample(); t.retire(false, false, Seq(BigInt(0)), fault = true);
        assert(t.memory.seen.size == t.before)
        t.parameters(words, pairs = Seq(0, 7)); t.sample(); t.retire(false, false, Seq(BigInt(0)), fault = true);
        assert(t.memory.seen.size == t.before)
        t.parameters(words); t.warp = 0; t.sample(); t.retire(false, false, Seq(BigInt(0)), fault = true);
        assert(t.memory.seen.size == t.before)
        t.warp = 1; t.sample(); t.retire(false, false, Seq(v.expected(0)))
        t.parameters(words, pairs = Seq(0)); t.sample(); t.retire(false, false, Seq(BigInt(0)), fault = true);
        assert(t.memory.seen.size == t.before)
        t.parameters(words, pairs = 1 until 8); t.sample(); t.retire(false, false, Seq(v.expected(0)))
        t.clear(); t.parameters(words, mask = 13); t.sample(vector = true, mask = 3)
        t.retire(true, false, Seq.fill(4)(BigInt(0)), fault = true);
        assert(t.memory.seen.size > t.before, "first active lane must have completed before incomplete lane faults")
        t.sample(vector = true, mask = 5);
        t.retire(true, false, (0 until 4).map(l => if (l == 0 || l == 2) v.expected(0) else previous(l)))
        t.sample(vector = true, mask = 0); t.retire(true, false, previous); assert(t.memory.seen.size == t.before)
        t.sample(vector = true, mask = 5, control = 0)
        t.retire(
          true,
          false,
          if (stage == 1) Seq.fill(4)(BigInt(0))
          else (0 until 4).map(l => if (l == 0 || l == 2) v.expected(0) else previous(l)),
          fault = stage == 1
        )
        if (stage == 1) assert(t.memory.seen.size == t.before, "missing helpers must fail before root reads")
        t.parameters(words); t.sample(vector = true, control = 0); t.retire(true, false, Seq.fill(4)(v.expected(0)))
        t.clear(); t.sample(); t.retire(false, false, Seq(BigInt(0)), fault = true);
        assert(t.memory.seen.size == t.before)
        t.parameters(words); t.sample(control = 8); t.retire(false, false, Seq(BigInt(0)), fault = true);
        assert(t.memory.seen.size == t.before)
        t.parameters(words.updated(13, BigInt(0x1000))); t.sample();
        t.retire(false, false, Seq(BigInt(0)), fault = true); assert(t.memory.seen.size == t.before)
        t.parameters(words); t.memory.faultAt = Set(v.address & ~BigInt(63)); t.sample(vector = true)
        t.retire(true, false, Seq.fill(4)(BigInt(0)), fault = true); t.memory.faultAt = Set.empty
        var cancelled = 0; var held = 0
        for (cut <- Seq(0, 1, 5, 10, 20, 40, 80, 160, 320, 640, 1280, 2560)) {
          t.sample(vector = true); for (_ <- 0 until cut) t.tick();
          val complete = d.io.vectorCommit.valid.peek().litToBoolean
          d.io.cancel.poke(true.B);
          t.retire(true, false, if (complete) Seq.fill(4)(v.expected(0)) else Seq.fill(4)(BigInt(0)), fault = !complete)
          if (complete) held += 1 else cancelled += 1
          t.sample(vector = true); t.retire(true, false, Seq.fill(4)(v.expected(0)))
        }
        assert(cancelled > 0 && held > 0)
        info(
          s"NATIVE_FLOAT_OPERAND_LIFETIME stage=$stage incompleteBeforeReads=true warpIsolation=true pair0RestartsTuple=true taskResetSameIdentity=true zeroMaskNoReads=true lateLaneFaultAtomic=true missingHelpers=true reservedControlsRejected=true cancellationCuts12=true cancelled=$cancelled held=$held healthyReuse=true"
        )
      }
    }
  for (stage <- 0 to 1)
    it should s"fetch integer texels from captured operands across every native format stage=$stage" in {
      simulate(new NativeShaderTextureUnit(GpuConfig(lanes = 4, warps = 2), stage)) { d =>
        val t = new Driver(d); roots(t.put, stage); t.clear()
        var samples = 0
        for (format <- 0 until 64) {
          t.warp = format % 2
          val target =
            if (format >= 54 || ImageFormatReference.format(ImageFormatReference.names(format)).depth) 0 else format % 4
          val v = install(t.put, t.byte, 0, format, target, stage, swizzle = Seq(3, 2, 5, 0))
          val words =
            Seq[BigInt](1, 1, if (target == 3) 1 else 0, if (target == 1) 2 else 0, if (target == 2) 5 else 0, 0) ++ Seq
              .fill(10)(BigInt(0))
          t.parameters(words, vector = format % 2 == 0)
          for (c <- 0 until 4) {
            t.issue(false, false, c, Seq.fill(4)(BigInt(0)), Seq.fill(4)(BigInt(0)), integer = true);
            t.retire(false, false, Seq(v.expected(c))); samples += 1
            t.issue(true, false, c, Seq.fill(4)(BigInt(0)), Seq.fill(4)(BigInt(0)), mask = 5, integer = true)
            t.retire(true, false, (0 until 4).map(l => if (l == 0 || l == 2) v.expected(c) else previous(l)));
            samples += 1
          }
        }
        assert(samples == 512 && !t.memory.seen.exists(r => r.address >= packet && r.address < packet + 4096))
        info(
          s"NATIVE_INTEGER_OPERANDS stage=$stage samples=$samples formats64=true components4=true scalarVector=true targets4=true rawCoordinates32=true onChipParameters=true noCoordinatePacketReads=true maskedInactiveOldVd=true warpBanks2=true"
        )
      }
    }
  for (stage <- Seq(1, 2, 5))
    it should s"bound captured texel fetches without hiding invalid resources or memory faults stage=$stage" in {
      val checked = stage != 1
      simulate(
        new NativeShaderTextureUnit(
          GpuConfig(lanes = 4, warps = 2),
          stage,
          sixStageTexture = checked,
          checkedComputeRoot = stage == 2
        )
      ) { d =>
        val t = new Driver(d); t.clear()
        val origin = Seq[BigInt](1, 1) ++ Seq.fill(14)(BigInt(0))
        val zero = Seq.fill(4)(BigInt(0))
        val high = BigInt("ffffffff", 16)
        val api = if (checked) 95 else 0
        val units = Seq.fill(4)(BigInt(api))
        val magic = BigInt(if (checked) "47585202" else "47585201", 16)
        def policy(bounded: Boolean): Unit = {
          roots(t.put, stage, count = 1)
          if (checked) {
            t.resourceVersion = 2
            d.io.bindingMap.get.activeMask.poke(1.U)
            d.io.bindingMap.get.words(0).poke(api.U)
            t.put(root + 18 * 4, 1); t.put(root + 19 * 4, api)
            t.put(bindings, BigInt("47584202", 16)); t.put(bindings + 7 * 4, api)
          }
          t.put(root, if (bounded) magic | 128 else magic)
          t.put(root + 8, if (bounded) 129 else 1)
        }
        def scalar(
            coords: Seq[BigInt],
            expected: BigInt = 0,
            c: Int = 0,
            fault: Boolean = false,
            ms: Boolean = false,
            address: Option[BigInt] = None
        ): Unit = {
          t.parameters(coords)
          t.issue(false, false, c, units, zero, integer = !ms, ms = ms)
          t.retire(false, false, Seq(expected), fault, address)
        }
        def noData(): Unit = assert(t.memory.seen.drop(t.before).forall(_.address < 0x20000))
        val view = install(t.put, t.byte, 0, 3, stage = stage, swizzle = Seq(0, 1, 2, 5))
        val outside = origin.updated(0, BigInt(2))
        val highLod = origin.updated(5, high)
        policy(false)
        scalar(outside, fault = true); noData()
        t.put(root + 8, 129)
        scalar(outside, fault = true); noData()
        t.put(root, magic | 128); t.put(root + 8, 1)
        scalar(outside, fault = true); noData()
        policy(true)
        scalar(origin, view.expected.head)
        scalar(origin, fp(1f), c = 3)
        scalar(origin.updated(0, high).updated(13, BigInt(2)), view.expected.head)
        for (
          miss <- Seq(
            outside,
            origin.updated(0, high),
            origin.updated(1, high),
            origin.updated(0, BigInt(0x7fffffff)).updated(13, BigInt(7)),
            highLod,
            origin.updated(5, BigInt(1))
          )
        ) {
          scalar(miss, c = 3); noData()
        }
        // Blend an active miss on each side of a valid lane with an inactive lane.
        t.parameters(outside)
        t.parameters(origin, mask = 2)
        t.parameters(highLod, mask = 4)
        t.issue(true, false, 0, units, zero, mask = 7, integer = true)
        t.retire(true, false, Seq(BigInt(0), view.expected.head, BigInt(0), previous(3)))
        assert(t.memory.seen.drop(t.before).count(_.address >= 0x20000) == 1)
        // Sampling and size share this exact root, with no change of semantics.
        t.parameters(Seq(fp(0.75f), fp(0.75f)) ++ origin.drop(2))
        t.sample(units = units); t.retire(false, false, Seq(view.expected.head))
        t.issue(false, false, 0, units, zero, query = true); t.retire(false, false, Seq(BigInt(2)))
        scalar(highLod.updated(13, BigInt(256)), fault = true); noData()
        scalar(outside.updated(4, high), fault = true); noData()
        for (
          (a, bad) <- Seq(
            root + 31 * 4 -> BigInt(1),
            bindings + 12 * 4 -> BigInt(1),
            bindings + 10 * 4 -> BigInt(2),
            bindings + 11 * 4 -> BigInt(1),
            samplers -> BigInt(0),
            levels + 17 * 4 -> BigInt(1)
          )
        ) {
          val saved = t.memory.word(a)
          t.put(a, bad); scalar(highLod, fault = true); noData(); t.put(a, saved)
        }
        for (a <- Seq(levels, view.address & ~BigInt(63))) {
          t.memory.faultAt = Set(a)
          scalar(if (a == levels) highLod else origin, fault = true, address = Some(a))
          t.memory.faultAt = Set.empty
          scalar(origin, view.expected.head)
        }
        t.parameters(highLod)
        t.issue(false, false, 0, units, zero, integer = true)
        t.until(t.memory.seen.drop(t.before).exists(_.address == levels))
        d.io.cancel.poke(true.B); t.retire(false, false, Seq(BigInt(0)), fault = true); noData()
        scalar(origin, view.expected.head)
        for ((target, field, valid, limit) <- Seq((1, 3, 2, 3), (2, 4, 5, 6), (3, 2, 1, 2))) {
          val v = install(t.put, t.byte, 0, 3, target, stage)
          policy(true)
          scalar(origin.updated(field, BigInt(valid)), v.expected.head)
          for (bad <- Seq(BigInt(limit), high)) { scalar(origin.updated(field, bad)); noData() }
        }
        val samples = Seq[BigInt](51, 52, 53, 54)
        installMS(t.put, t.byte, 0, TextureImageFormat.id("R32UI"), samples, stage, interleaved = true)
        policy(true)
        scalar(origin.updated(6, BigInt(3)), 54, ms = true)
        for (bad <- Seq(BigInt(4), BigInt(8), high)) {
          scalar(origin.updated(6, bad), ms = true); noData()
        }
        policy(false); scalar(origin.updated(6, BigInt(8)), fault = true, ms = true); noData()
        val buffer = installBuffer(t.put, t.byte, 0, TextureImageFormat.id("R32I"), stage = stage)
        policy(true)
        val first = Seq.fill(16)(BigInt(0))
        for (bad <- Seq(BigInt(65536), high)) {
          scalar(first.updated(0, bad)); noData()
        }
        scalar(first.updated(0, BigInt(65535)), buffer.expected.head)
        policy(false); scalar(first.updated(0, high), fault = true); noData()
      }
    }

  for (stage <- 0 to 1) it should s"fetch explicit multisample texels through the sample operand stage=$stage" in {
    simulate(new NativeShaderTextureUnit(GpuConfig(lanes = 4, warps = 2), stage)) { d =>
      val t = new Driver(d); roots(t.put, stage); t.clear()
      val format = ImageFormatReference.names.indexOf("R32UI")
      val values = Seq(0x5000, 0x7000).map(base => (0 until 4).map(s => BigInt(base + s)))
      installMS(t.put, t.byte, 0, format, values(0), stage, interleaved = false)
      installMS(t.put, t.byte, 1, format, values(1), stage, interleaved = true)
      for (s <- 0 until 4; unit <- values.indices) {
        val value = values(unit)(s)
        val binding = Seq.fill(4)(BigInt(unit))
        t.parameters(Seq[BigInt](1, 1, 0, 0, 0, 0, s) ++ Seq.fill(9)(BigInt(0)))
        t.issue(false, false, 0, binding, Seq.fill(4)(BigInt(0)), ms = true)
        t.retire(false, false, Seq(value))
        t.issue(true, false, 0, binding, Seq.fill(4)(BigInt(0)), mask = 5, ms = true)
        t.retire(true, false, Seq(value, previous(1), value, previous(3)))
      }
      info(s"NATIVE_MULTISAMPLE_FETCH stage=$stage samples=4 planar=true interleaved=true componentSelector=true")
    }
  }
  for (stage <- 0 to 1)
    it should s"apply checked signed integer offsets and retain captured fetch bounds and task lifetime stage=$stage" in {
      simulate(new NativeShaderTextureUnit(GpuConfig(lanes = 4, warps = 2), stage)) { d =>
        val t = new Driver(d); roots(t.put, stage); t.clear()
        val format = ImageFormatReference.names.indexOf("RGBA32UI");
        var view = install(t.put, t.byte, 0, format, 0, stage)
        val base = Seq[BigInt](1, 1, 0, 0, 0, 0) ++ Seq.fill(10)(BigInt(0))
        def fetch(words: Seq[BigInt], expected: BigInt, fault: Boolean = false, control: Int = 0): Unit = {
          t.parameters(words);
          t.issue(false, false, 0, Seq.fill(4)(BigInt(0)), Seq.fill(4)(BigInt(control)), integer = true);
          t.retire(false, false, Seq(expected), fault)
        }
        fetch(base.updated(0, BigInt(0)).updated(13, BigInt(1)), view.expected(0));
        fetch(base.updated(0, BigInt(2)).updated(13, BigInt(15)), view.expected(0))
        fetch(base.updated(0, BigInt(0xffffffffL)).updated(13, BigInt(2)), view.expected(0))
        fetch(base.updated(0, BigInt(0)).updated(13, BigInt(15)), 0, fault = true);
        fetch(base.updated(0, BigInt(0x7fffffffL)).updated(13, BigInt(7)), 0, fault = true)
        fetch(base.updated(5, BigInt(0x10000000L)), 0, fault = true);
        fetch(base.updated(4, BigInt(0x10000005L)), 0, fault = true)
        fetch(base.updated(13, BigInt(0x1000)), 0, fault = true); assert(t.memory.seen.size == t.before)
        for (word <- 6 to 12) { fetch(base.updated(word, 1), 0, fault = true); assert(t.memory.seen.size == t.before) }
        fetch(base, 0, fault = true, control = 1); assert(t.memory.seen.size == t.before)
        for (target <- 0 to 3) {
          view = install(t.put, t.byte, 0, format, target, stage)
          val words = base.updated(3, BigInt(if (target == 1) 2 else 0)).updated(4, BigInt(if (target == 2) 5 else 0))
          if (target == 3) fetch(words.updated(13, BigInt(256)), view.expected(0))
          else fetch(words.updated(13, BigInt(256)), 0, fault = true)
          if (target == 2) fetch(words.updated(13, BigInt(1)), 0, fault = true)
        }
        view = install(t.put, t.byte, 0, format, 0, stage); t.parameters(base)
        t.issue(
          true,
          false,
          0,
          Seq(BigInt(0), BigInt(0), BigInt(0), BigInt(0xffffffffL)),
          Seq.fill(4)(BigInt(0)),
          integer = true
        )
        t.retire(true, false, Seq.fill(4)(BigInt(0)), fault = true)
        t.issue(true, false, 0, Seq.fill(4)(BigInt(0)), Seq.fill(4)(BigInt(0)), mask = 0, integer = true);
        t.retire(true, false, previous); assert(t.memory.seen.size == t.before)
        t.clear(); t.issue(false, false, 0, Seq.fill(4)(BigInt(0)), Seq.fill(4)(BigInt(0)), integer = true)
        t.retire(false, false, Seq(BigInt(0)), fault = true); assert(t.memory.seen.size == t.before);
        fetch(base, view.expected(0))
        info(
          s"NATIVE_INTEGER_BOUNDS stage=$stage signedOffsetBeforeBounds=true negativeCoordinatePlusOffset=true highCoordinateAndLevelRejected=true fullFaceWidth=true unusedOperandWordsRejected=true reservedControls=true targetSpecificOffsets=true lateLaneFaultAtomic=true zeroMaskNoReads=true taskReset=true healthyReuse=true"
        )
      }
    }
  for (stage <- 0 to 1)
    it should s"drain captured integer fetch cancellation and memory faults before reuse stage=$stage" in {
      simulate(new NativeShaderTextureUnit(GpuConfig(lanes = 4, warps = 2), stage)) { d =>
        val t = new Driver(d); roots(t.put, stage); t.clear()
        val view = install(t.put, t.byte, 0, 3, 0, stage); t.parameters(Seq[BigInt](1, 1) ++ Seq.fill(14)(BigInt(0)))
        var cancelled = 0; var held = 0
        for (cut <- Seq(0, 1, 3, 7, 15, 25, 40, 60, 90, 140, 700, 1200)) {
          t.issue(true, false, 0, Seq.fill(4)(BigInt(0)), Seq.fill(4)(BigInt(0)), integer = true)
          for (_ <- 0 until cut if !d.io.vectorCommit.valid.peek().litToBoolean) t.tick()
          val complete = d.io.vectorCommit.valid.peek().litToBoolean
          d.io.cancel.poke(true.B);
          t.retire(
            true,
            false,
            if (complete) Seq.fill(4)(view.expected(0)) else Seq.fill(4)(BigInt(0)),
            fault = !complete
          )
          if (complete) held += 1 else cancelled += 1
          t.issue(false, false, 0, Seq.fill(4)(BigInt(0)), Seq.fill(4)(BigInt(0)), integer = true);
          t.retire(false, false, Seq(view.expected(0)))
        }
        t.memory.faultAt = Set(view.address & ~BigInt(63))
        t.issue(false, false, 0, Seq.fill(4)(BigInt(0)), Seq.fill(4)(BigInt(0)), integer = true);
        t.retire(false, false, Seq(BigInt(0)), fault = true)
        t.memory.faultAt = Set.empty
        t.issue(false, false, 0, Seq.fill(4)(BigInt(0)), Seq.fill(4)(BigInt(0)), integer = true);
        t.retire(false, false, Seq(view.expected(0)))
        info(
          s"NATIVE_INTEGER_DRAIN stage=$stage cuts12=true cancelled=$cancelled held=$held memoryFault=true immutableHeldRetirement=true physicalCredits2=true healthyReuse=true"
        )
      }
    }

  for (stage <- 0 to 1)
    it should s"add the captured image base level to shader integer LOD without wrapping stage=$stage" in {
      simulate(new NativeShaderTextureUnit(GpuConfig(lanes = 4, warps = 2), stage)) { d =>
        val t = new Driver(d); roots(t.put, stage); t.clear()
        install(t.put, t.byte, 0, 3, 0, stage)
        t.put(images + 10 * 4, 15); t.put(images + 11 * 4, 8); t.put(images + 12 * 4, 8);
        t.put(images + 20 * 4, levels + 16 * 128)
        t.put(samplers + 7 * 4, 2) // Mipmapped nearest keeps every selected defined level complete.
        for (level <- 0 until 16) {
          val size = (8 >> level).max(1); val address = BigInt(0x20000 + level * 256)
          NativeTextureFetchTestData.words(
            t.put,
            levels + level * 128,
            Seq[BigInt](
              BigInt("47584c01", 16),
              128,
              1,
              7,
              11,
              13,
              level,
              0,
              level,
              0x20000,
              0x21000,
              0,
              address,
              size,
              size,
              1,
              1,
              size * 4,
              0,
              0,
              0,
              0,
              0,
              0,
              4
            ),
            32
          )
          for (y <- 0 until size; x <- 0 until size)
            t.put(address + (y * size + x) * 4, BigInt(0xff000000L + level + 1))
        }
        var checks = 0
        for (base <- 1 until 16) {
          t.put(images + 9 * 4, base)
          for (lod <- 0 to (3 - base).max(0)) {
            t.parameters(Seq.fill(16)(BigInt(0)).updated(5, BigInt(lod)))
            for (vector <- Seq(false, true)) {
              t.issue(vector, false, 0, Seq.fill(4)(BigInt(0)), Seq.fill(4)(BigInt(0)), integer = true)
              val expected = ImageFormatReference.decode("RGBA8", BigInt(0xff000000L + base + lod + 1))(0)
              withClue(
                s"relative LOD stage=$stage base=$base lod=$lod vector=$vector reads=${t.memory.seen.takeRight(10)} "
              ) { t.retire(vector, false, Seq.fill(4)(expected)) };
              checks += 1
            }
          }
          if (base <= 2) for (min <- 0 to 1) {
            t.put(samplers + 7 * 4, min); t.parameters(Seq.fill(16)(BigInt(0)).updated(5, BigInt(1)))
            val expected = ImageFormatReference.decode("RGBA8", BigInt(0xff000000L + base + 2))(0)
            def query(bad: Boolean): Unit = {
              t.issue(false, false, 0, Seq.fill(4)(BigInt(0)), Seq.fill(4)(BigInt(0)), integer = true)
              t.retire(false, false, Seq(if (bad) BigInt(0) else expected), fault = bad); checks += 1
            }
            query(false)
            t.put(levels + base * 128 + 13 * 4, 0); query(true)
            val texel = BigInt(0x20000 + (base + 1) * 256)
            assert(
              !t.memory.seen.drop(t.before).exists(_.address == texel),
              "failed base validation issued a selected texel read"
            )
            t.put(levels + base * 128 + 13 * 4, (8 >> base).max(1)); query(false)
          }
          t.put(samplers + 7 * 4, 2)
          for (lod <- Seq(BigInt(16 - base), BigInt(0xffffffffL), BigInt(0x10000000L))) {
            t.parameters(Seq.fill(16)(BigInt(0)).updated(5, lod))
            t.issue(false, false, 0, Seq.fill(4)(BigInt(0)), Seq.fill(4)(BigInt(0)), integer = true)
            t.retire(false, false, Seq(BigInt(0)), fault = true); checks += 1
          }
        }
        info(
          s"NATIVE_INTEGER_RELATIVE_LOD stage=$stage checks=$checks baseLevels15=true relativeLOD0to2=true exactDifferentMipTexels=true fullWidthInvalidAndNegativeRejected=true noLevelWrap=true scalarVector=true nonmipBaseValidationAndSelectedView=true"
        )
      }
    }

  for (stage <- 0 to 1)
    it should s"track the selected integer mip descriptor after it crosses the table origin page stage=$stage" in {
      simulate(new NativeShaderTextureUnit(GpuConfig(lanes = 4, warps = 2), stage)) { d =>
        val t = new Driver(d); roots(t.put, stage); t.clear()
        val unit = 31; val view = install(t.put, t.byte, unit, 3, 0, stage)
        val table = levels + unit * 128; val selected = table + 128
        val words = (0 until 32).map(w =>
          (0 until 4).foldLeft(BigInt(0))((v, b) =>
            v | (BigInt(t.memory.bytes.getOrElse(table + w * 4 + b, 0)) << (8 * b))
          )
        )
        words.zipWithIndex.foreach { case (v, w) => t.put(selected + w * 4, v) }; t.put(selected + 6 * 4, 1);
        t.put(selected + 8 * 4, 1)
        val image = images + unit * 128; t.put(image + 9 * 4, 1); t.put(image + 10 * 4, 1); t.put(image + 11 * 4, 4);
        t.put(image + 12 * 4, 4); t.put(image + 20 * 4, table + 256)
        t.parameters(Seq[BigInt](1, 1) ++ Seq.fill(14)(BigInt(0)))
        t.issue(false, false, 0, Seq.fill(4)(BigInt(unit)), Seq.fill(4)(BigInt(0)), integer = true)
        t.retire(false, false, Seq(view.expected(0)))
        val pages = t.memory.seen.drop(t.before).map(_.address & ~BigInt(4095)).toSet
        val oldPage = table & ~BigInt(4095); val selectedPage = selected & ~BigInt(4095)
        assert(oldPage == 0x12000 && selectedPage == 0x13000)
        val required =
          if (java.lang.Boolean.getBoolean("opengpu.nativeIntegerOldMipPageAssertion")) oldPage else selectedPage
        assert(
          pages.contains(required),
          s"selected mip requires page${required.toString(16)}; actual pages=${pages.toSeq.sorted.map(_.toString(16))}"
        )
        assert(!pages.contains(oldPage), "selected-level-only admission must not read unselected table-origin metadata")
        info(
          s"NATIVE_INTEGER_MIP_PAGE stage=$stage unit31=true imageBase1=true shaderLOD0=true tableOriginPage12000=true selectedPage13000=true originNotRead=true healthyFetch=true"
        )
      }
    }

  for (stage <- 0 to 1)
    it should s"query every texture format and target without operand tuples sampler reads or texel reads stage=$stage" in {
      simulate(new NativeShaderTextureUnit(GpuConfig(lanes = 4, warps = 2), stage)) { d =>
        val t = new Driver(d); roots(t.put, stage); t.clear()
        var queries = 0
        for (format <- 0 until 64) {
          val target =
            if (format >= 54 || ImageFormatReference.format(ImageFormatReference.names(format)).depth) 0 else format % 4
          install(t.put, t.byte, 0, format, target, stage)
          // An unusable sampler handle and unreadable sampler/data pages must not
          // affect a metadata-only size query, including integer/depth formats.
          t.put(bindings + 9 * 4, BigInt("ffffffff", 16))
          t.memory.beforeRequest = r =>
            assert(
              !r.write && r.tag < 2 && r.address < 0x20000 && !(r.address >= samplers && r.address < samplers + 2048)
            )
          val dims = Seq[BigInt](
            if (format >= 54) 7 else 2,
            if (format >= 54) 5 else 2,
            if (target == 1) 3 else if (target == 3) 2 else 0
          )
          for (c <- 0 until 3; vector <- Seq(false, true)) {
            t.issue(vector, false, c, Seq.fill(4)(BigInt(0)), Seq.fill(4)(BigInt(0)), mask = 5, query = true)
            t.retire(
              vector,
              false,
              if (vector) (0 until 4).map(l => if (l == 0 || l == 2) dims(c) else previous(l)) else Seq(dims(c))
            );
            queries += 1
          }
        }
        assert(queries == 384)
        info(
          s"NATIVE_TEXTURE_SIZE_FORMATS stage=$stage queries=$queries formats64=true targets4=true scalarVector=true noOperandTuple=true noSamplerOrTexelReads=true inactiveOldVd=true immutableRetirement=true"
        )
      }
    }
  it should "fetch and query all buffer formats beyond image extents while rejecting filtered access and invalid ranges" in {
    simulate(new NativeShaderTextureUnit(GpuConfig(lanes = 4, warps = 2), stage = 2)) { d =>
      val t = new Driver(d); roots(t.put, stage = 2); t.clear()
      // This list is the normative buffer table, not every texture storage ID.
      val names = Vector(
        "R8",
        "R16F",
        "R32F",
        "R8I",
        "R16I",
        "R32I",
        "R8UI",
        "R16UI",
        "R32UI",
        "RG8",
        "RG16F",
        "RG32F",
        "RG8I",
        "RG16I",
        "RG32I",
        "RG8UI",
        "RG16UI",
        "RG32UI",
        "RGB32F",
        "RGB32I",
        "RGB32UI",
        "RGBA8",
        "RGBA16F",
        "RGBA32F",
        "RGBA8I",
        "RGBA16I",
        "RGBA32I",
        "RGBA8UI",
        "RGBA16UI",
        "RGBA32UI"
      )
      val words = Seq[BigInt](65535, 0) ++ Seq.fill(14)(BigInt(0)); val units = Seq.fill(4)(BigInt(31))
      def captured(c: Int = 0, expected: BigInt = 0, fault: Boolean = false): Unit = {
        t.issue(false, false, c, units, Seq.fill(4)(BigInt(0)), integer = true)
        t.retire(false, false, Seq(expected), fault = fault)
      }
      def noSamplerRead(): Unit =
        assert(t.memory.seen.drop(t.before).forall(r => !(r.address >= samplers && r.address < samplers + 2048)))
      for ((name, index) <- names.zipWithIndex) {
        roots(t.put, stage = 2)
        val format = TextureImageFormat.id(name); val v = installBuffer(t.put, t.byte, 31, format)
        // Exercise absent, malformed and faulting sampler state. None is an
        // input to buffer fetch: the actual memory trace must contain no GXS.
        t.put(bindings + 31 * 64 + 9 * 4, BigInt("ffffffff", 16))
        t.put(samplers + 31 * 64, 0)
        t.memory.faultAt = (0 until 32).map(n => samplers + n * 64).toSet
        if (index % 3 == 1) {
          for (n <- Seq(14, 16, 17)) t.put(root + n * 4, 0)
          for (n <- 0 until 64) t.memory.bytes.remove(samplers + 31 * 64 + n)
        } else if (index % 3 == 2) { t.put(root + 14 * 4, 1); t.put(root + 16 * 4, 2) }
        t.parameters(words)
        for (c <- 0 until 4) { captured(c, v.expected(c)); noSamplerRead() }
        assert(t.memory.seen.drop(t.before).exists(_.address == (v.address & ~BigInt(63))))
        // The packet-backed typed opcode uses the same checked buffer address.
        coordinates(t.put, target = 5, x = 65535, y = 0)
        t.context(); zero(d.io.in.bits); val q = d.io.in.bits
        q.decode.instruction.poke(scalar(0).U); q.decode.warpId.poke(1.U); q.decode.pc.poke(0x200.U)
        q.decode.activeMask.poke(15.U); q.rs1Data.poke(packet.U); q.rs2Data.poke(31.U)
        d.io.in.valid.poke(true.B); t.until(d.io.in.ready.peek().litToBoolean); t.tick(); d.io.in.valid.poke(false.B)
        zero(q); zero(d.io.resources); zero(d.io.identity); t.retire(false, false, Seq(v.expected(0))); noSamplerRead()
        t.issue(true, false, 0, units, Seq.fill(4)(BigInt(0)), mask = 5, integer = true)
        t.retire(true, false, Seq(v.expected(0), previous(1), v.expected(0), previous(3)))
        noSamplerRead()
        // textureSize is scalar and independent of GXS or texel data reads.
        t.issue(false, false, 0, units, Seq.fill(4)(BigInt(0)), query = true);
        t.retire(false, false, Seq(BigInt(65536)))
        assert(
          t.memory.seen
            .drop(t.before)
            .forall(r =>
              r.address < 0x20000 &&
                !(r.address >= samplers && r.address < samplers + 2048)
            )
        )
        t.sample(units = units); t.retire(false, false, Seq(BigInt(0)), fault = true)
        assert(t.memory.seen.drop(t.before).forall(_.address < BigInt("ffe00000", 16)))
        for (x <- Seq(BigInt(65536), BigInt("ffffffff", 16))) {
          t.parameters(words.updated(0, x)); captured(fault = true)
          assert(t.memory.seen.drop(t.before).forall(_.address < BigInt("ffe00000", 16)))
        }
        t.parameters(words)
        val level = levels + 31 * 128; val original = t.memory.word(level + 26 * 4)
        val bytes = ImageFormatReference.format(name).bytes
        t.put(level + 26 * 4, BigInt(65536) * bytes - 1); captured(fault = true)
        assert(t.memory.seen.drop(t.before).forall(_.address < BigInt("ffe00000", 16)))
        t.put(level + 26 * 4, original)
        val fresh = v.raw ^ BigInt(1)
        for (n <- 0 until bytes) t.byte(v.address + n, ((fresh >> (8 * n)) & 255).toInt)
        captured(expected = View(v.address, format, fresh, 5).expected(0)); noSamplerRead()
      }
      // A buffer hint cannot bypass the independently decoded image target.
      roots(t.put, stage = 2); install(t.put, t.byte, 31, 3, stage = 2)
      t.put(bindings + 31 * 64 + 11 * 4, 5); t.parameters(words); captured(fault = true)
      assert(t.memory.seen.drop(t.before).forall(_.address < 0x20000)); noSamplerRead()
      // A nonbuffer binding in the same table still owns and faults on GXS.
      val ordinary = install(t.put, t.byte, 0, 3, stage = 2)
      t.parameters(Seq[BigInt](1, 1) ++ Seq.fill(14)(BigInt(0)))
      t.issue(false, false, 0, Seq.fill(4)(BigInt(0)), Seq.fill(4)(BigInt(0)), integer = true)
      t.retire(false, false, Seq(BigInt(0)), fault = true, faultAddress = Some(samplers))
      assert(t.memory.seen.drop(t.before).exists(_.address == samplers))
      assert(t.memory.seen.drop(t.before).forall(_.address < 0x20000))
      t.memory.faultAt = Set.empty
      t.issue(false, false, 0, Seq.fill(4)(BigInt(0)), Seq.fill(4)(BigInt(0)), integer = true)
      t.retire(false, false, Seq(ordinary.expected(0)))
      info(
        "BUFFER_TEXTURE_NATIVE formats30=true count65536=true binding31=true scalarPacketCapturedVector=true noSamplerDependency=true absentInvalidFaultingSamplers=true nonbufferSamplerFaultAndReuse=true sizeWithoutSamplerData=true targetHintChecked=true unfilteredOnly=true fullWidthCoordinates=true metadataFaultAndFreshReuse=true heldRetirementAndCreditDrain=true componentOnly=true"
      )
    }
  }
  private def sizeImage(t: Driver, unit: Int, target: Int, base: Int, maximum: Int = 15, stage: Int = 0): Unit = {
    val allocation = BigInt(0x20000) + unit * 0x20000; val table = BigInt(0x18000) + unit * 0x1000
    val rw = 13; val rh = if (target == 2) 13 else 9; val rd = if (target == 3) 5 else 1;
    val layers = if (target == 1) 7 else 1
    words(
      t.put,
      bindings + unit * 64,
      Seq[BigInt](BigInt("47584201", 16), 64, 1) ++ defaultIdentity ++ Seq[BigInt](
        stage,
        unit,
        unit,
        BigInt("ffffffff", 16),
        0,
        target
      ),
      16
    )
    words(
      t.put,
      images + unit * 128,
      Seq[BigInt](BigInt("47584901", 16), 128, 1) ++ defaultIdentity ++ Seq[BigInt](
        unit,
        target,
        3,
        base,
        maximum,
        rw,
        rh,
        rd,
        layers,
        allocation,
        allocation + 0x10000,
        0,
        1,
        table,
        table + 2048,
        0,
        0
      ),
      32
    )
    for (level <- 0 to 15) {
      val width = math.max(1, rw >> level); val height = math.max(1, rh >> level); val depth = math.max(1, rd >> level)
      val row = width * 4; val plane = row * height
      words(
        t.put,
        table + level * 128,
        Seq[BigInt](BigInt("47584c01", 16), 128, 1) ++ defaultIdentity ++ Seq[BigInt](
          level,
          target,
          level,
          allocation,
          allocation + 0x10000,
          0,
          allocation + level * 4096,
          width,
          height,
          depth,
          layers,
          row,
          0,
          if (target == 3) plane else 0,
          0,
          if (target == 1 || target == 2) plane else 0,
          0,
          0,
          4
        ),
        32
      )
    }
  }
  for (stage <- 0 to 1)
    it should s"query base relative NPOT mip sizes and drain malformed metadata cancellation and late lane faults stage=$stage" in {
      simulate(new NativeShaderTextureUnit(GpuConfig(lanes = 4, warps = 2), stage)) { d =>
        val t = new Driver(d); roots(t.put, stage); t.clear()
        var queries = 0
        def query(c: Int, unit: BigInt = 0, lod: BigInt = 0, fault: Boolean = false, value: BigInt = 0): Unit = {
          t.issue(false, false, c, Seq.fill(4)(unit), Seq.fill(4)(lod), query = true);
          t.retire(false, false, Seq(value), fault); queries += 1
        }
        for (base <- 0 to 15; target <- 0 to 3) {
          sizeImage(t, 0, target, base, stage = stage)
          val last = math.max(base, 3)
          for (lod <- 0 to last - base; c <- 0 until 3) {
            val level = base + lod
            val expected =
              if (c == 0) math.max(1, 13 >> level)
              else if (c == 1) math.max(1, (if (target == 2) 13 else 9) >> level)
              else if (target == 1) 7
              else if (target == 3) math.max(1, 5 >> level)
              else 0
            query(c, lod = lod, value = expected)
          }
          for (lod <- Seq(BigInt(last - base + 1), BigInt("ffffffff", 16), BigInt("80000000", 16)))
            query(0, lod = lod, fault = true)
        }
        for (unit <- 0 until 4) sizeImage(t, unit, unit, 1, stage = stage)
        t.memory.beforeRequest = r =>
          assert(
            !r.write && r.tag < 2 && r.address < 0x20000 && !(r.address >= samplers && r.address < samplers + 2048)
          )
        t.issue(true, false, 2, (0 until 4).map(BigInt(_)), Seq.fill(4)(BigInt(0)), query = true)
        t.retire(true, false, Seq[BigInt](0, 7, 0, 2))
        // A later lane's bad full-width unit suppresses all destination lanes.
        t.issue(true, false, 0, Seq[BigInt](0, 1, 2, BigInt("ffffffff", 16)), Seq.fill(4)(BigInt(0)), query = true)
        t.retire(true, false, Seq.fill(4)(BigInt(0)), fault = true)
        t.issue(true, false, 0, Seq.fill(4)(BigInt("ffffffff", 16)), Seq.fill(4)(BigInt(0)), mask = 0, query = true)
        t.retire(true, false, previous); assert(t.memory.seen.size == t.before)
        // Invalidate the selected header before testing a physical metadata fault.
        d.io.invalidate.poke(true.B); t.tick(); d.io.invalidate.poke(false.B)
        t.memory.faultAt = Set(images & ~BigInt(63));
        t.issue(false, false, 0, Seq.fill(4)(BigInt(0)), Seq.fill(4)(BigInt(0)), query = true)
        t.retire(false, false, Seq(BigInt(0)), fault = true, faultAddress = Some(images)); t.memory.faultAt = Set.empty
        sizeImage(t, 0, 0, 1, stage = stage); t.put(images + 3 * 4, 99); query(0, fault = true);
        sizeImage(t, 0, 0, 1, stage = stage)
        t.put(bindings + 11 * 4, 3); query(0, fault = true); t.put(bindings + 11 * 4, 0)
        t.put(bindings + 10 * 4, 2); query(0, fault = true); t.put(bindings + 10 * 4, 0)
        var cancelled = 0; var held = 0
        for (cut <- Seq(0, 1, 5, 10, 20, 40, 80, 160, 320, 640, 1280, 2560)) {
          t.issue(true, false, 0, Seq.fill(4)(BigInt(0)), Seq.fill(4)(BigInt(0)), query = true)
          for (_ <- 0 until cut) t.tick(); val complete = d.io.vectorCommit.valid.peek().litToBoolean
          d.io.cancel.poke(true.B);
          t.retire(true, false, Seq.fill(4)(if (complete) BigInt(6) else BigInt(0)), fault = !complete)
          if (complete) held += 1 else cancelled += 1
          query(0, value = 6)
        }
        assert(cancelled > 0 && held > 0)
        info(
          s"NATIVE_TEXTURE_SIZE_LEVELS stage=$stage queries=$queries baseLevels16=true NPOT=true targets4=true fullWidthLOD=true layerCountNotMipped=true cubeSize2=true perLaneBindings=true lateLaneFaultAtomic=true zeroMaskNoReads=true metadataFaultAndIdentity=true cancellationCuts12=true cancelled=$cancelled held=$held healthyReuse=true"
        )
      }
    }

  it should "return gathered taps for gather opcodes and offset modes" in {
    simulate(new NativeShaderTextureUnit(GpuConfig(lanes = 4, warps = 2), stage = 1)) { d =>
      val t = new Driver(d); roots(t.put, stage = 1); t.clear()
      val unit = 15; val format = TextureImageFormat.id("RGBA8")
      val swizzle =
        Seq(TextureImageSwizzle.blue, TextureImageSwizzle.one, TextureImageSwizzle.green, TextureImageSwizzle.red)
      val palette = Seq(0x44332211L, 0x88776655L, 0xccbbaa99L, 0xffeedd80L).map(BigInt(_))
      val view = install(t.put, t.byte, unit, format, stage = 1, swizzle = swizzle)
      val row = 13; val data = view.address - 4 - row
      for (y <- 0 until 2; x <- 0 until 2; n <- 0 until 4)
        t.byte(data + y * row + x * 4 + n, ((palette(y * 2 + x) >> (8 * n)) & 255).toInt)

      // A normal mipmapped lookup at clamped LOD 1 would read the other level.
      val allocation = data - 60; val mipData = allocation + 128; val mipRecord = levels + (unit + 1) * 128
      t.put(images + unit * 128 + 10 * 4, 1)
      t.put(images + unit * 128 + 20 * 4, mipRecord + 128)
      words(
        t.put,
        mipRecord,
        Seq[BigInt](0x47584c01, 128, 1) ++ defaultIdentity ++
          Seq[BigInt](1, 0, 1, allocation, allocation + 4096, 0, mipData, 1, 1, 1, 1, 4, 0, 0, 0, 0, 0, 0, 4),
        32
      )
      t.put(mipData, 0xffffffffL)
      t.put(samplers + unit * 64 + 7 * 4, 2)
      t.put(samplers + unit * 64 + 12 * 4, fp(1.0f))
      t.put(samplers + unit * 64 + 13 * 4, fp(1.0f))

      def packet(firstOffsets: Int, lastOffsets: Int): Seq[BigInt] =
        Seq(fp(0.5f), fp(0.5f)) ++ Seq.fill(11)(BigInt(0)) ++ Seq[BigInt](firstOffsets, lastOffsets, 0)
      val modes = Seq(
        (0, 0, Seq(2, 3, 1, 0)),
        (1, 0, Seq(3, 2, 0, 1)),
        (0xf100, 0x0f10, Seq(0, 3, 2, 1)) // Per-tap offsets (0,0), (1,-1), (0,1), (-1,0).
      )
      for (vector <- Seq(false, true); ((first, last, expectedTaps), mode) <- modes.zipWithIndex; component <- 0 to 1) {
        t.parameters(packet(first, last), vector = vector)
        val control = BigInt((mode << 3) | (component << 5))
        for ((texel, tap) <- expectedTaps.zipWithIndex) {
          t.issue(vector, false, tap, Seq.fill(4)(BigInt(unit)), Seq.fill(4)(control), gather = true)
          val expected = View(data, format, palette(texel), 0, swizzle).expected(component)
          t.retire(vector, false, Seq.fill(4)(expected))
          assert(t.memory.seen.drop(t.before).forall(_.address != mipData))
        }
      }
      for ((word13, word14, mode) <- Seq((1, 0, 0), (0x100, 0, 1), (0x10000, 0, 2), (0, 0x10000, 2), (0, 0, 3))) {
        t.parameters(packet(word13, word14), vector = false)
        t.issue(false, false, 0, Seq.fill(4)(BigInt(unit)), Seq.fill(4)(BigInt(mode << 3)), gather = true)
        t.retire(false, false, Seq(BigInt(0)), fault = true)
        assert(t.memory.seen.size == t.before)
      }
      info("TEXTURE_GATHER_ISA modes3=true scalarVector=true componentSwizzle=true baseMip=true paddingRejected=true")
    }
  }
}
