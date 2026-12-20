package opengpu.graphics

import chisel3._
import opengpu.command.GpuCommandOpcode
import opengpu.config.GpuConfig
import opengpu.system.GpuSystem
import opengpu.testutil.GpuSim._
import org.scalatest.flatspec.AnyFlatSpec

private class SixStageTextureNamespaceHarness extends Module {
  val io = IO(new Bundle {
    val resources = Input(new SixStageTextureTaskResources)
    val legal = Output(Bool())
  })
  io.legal := SixStageTextureTaskResources.legal(io.resources)
}

/** Exercise the checked resource map and texture engines with instruction and memory peers. */
class SixStageTextureSpec extends AnyFlatSpec {
  import WindowRecordTest._
  private val root = BigInt(0x9000); private val bindings = BigInt(0xb000)
  private val images = BigInt(0x10000); private val samplers = BigInt(0x14000)
  private val levels = BigInt(0x12000); private val allocation = BigInt(0x20000)
  private val packet = BigInt(0x80000); private val value = BigInt("13579bdf", 16)
  private val api = (0 until 32).map(i => if (i == 17) 95 else if (i == 31) 17 else i)
  private val maps =
    (0 until 8).map(w => (0 until 4).foldLeft(BigInt(0))((v, j) => v | (BigInt(api(w * 4 + j)) << (7 * j))))
  it should "count shared texture units once per active stage and enforce the combined limit" in {
    simulate(new SixStageTextureNamespaceHarness) { d =>
      zero(d.io)
      def bind(stage: Int, units: Seq[Int]): Unit = {
        val scope = d.io.resources.stage(stage)
        scope.resources.version.poke(2.U)
        scope.resources.address.poke(((stage + 1) * 4096).U)
        scope.bindingMap.activeMask.poke(((BigInt(1) << units.size) - 1).U)
        units.padTo(32, 0).grouped(4).zip(scope.bindingMap.words.iterator).foreach { case (group, word) =>
          word.poke(group.zipWithIndex.map { case (unit, index) => BigInt(unit) << (7 * index) }.sum.U)
        }
        d.clock.step()
      }

      val shared = 80 to 95
      for (stage <- 0 until 6) bind(stage, shared)
      d.io.legal.expect(true.B)
      bind(5, shared :+ 0)
      d.io.legal.expect(false.B)
      bind(5, shared.updated(15, 94))
      d.io.legal.expect(false.B)
      bind(5, shared.updated(15, 96))
      d.io.legal.expect(false.B)
      bind(5, shared)
      d.io.legal.expect(true.B)
    }
  }

  private def instruction(fn: Int, field: Int = 0, param: Boolean = false): BigInt =
    (BigInt(fn) << 25) | (BigInt(6) << 20) | (BigInt(5) << 15) | (BigInt(field) << 12) |
      (if (param) BigInt(0) else BigInt(10) << 7) | 0x0b
  private class Driver(val d: NativeShaderTextureUnit, stage: Int, newMode: Boolean = true) {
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
    def tick(): Unit = { memory.drive(); memory.capture(); d.clock.step() }
    def until(p: => Boolean): Unit = {
      var n = 0; while (!p && n < 30000) { tick(); n += 1 };
      assert(p, s"stage$stage sampler stalled ${memory.seen.takeRight(6)}")
    }
    def put(a: BigInt, v: BigInt): Unit = memory.putWord(a, v)
    def words(a: BigInt, v: Seq[BigInt], size: Int): Unit =
      v.padTo(size, BigInt(0)).zipWithIndex.foreach { case (w, i) => put(a + 4 * i, w) }
    def context(): Unit = {
      d.io.resources.version.poke(2.U); d.io.resources.address.poke(root.U); identity(d.io.identity)
      if (newMode) {
        d.io.bindingMap.get.activeMask.poke("hffffffff".U)
        maps.zip(d.io.bindingMap.get.words).foreach { case (v, w) => w.poke(v.U) }
      }
    }
    def install(): Unit = {
      val id = Seq[BigInt](7, 11, 13)
      words(
        root,
        Seq[BigInt](BigInt("47585202", 16), 128, 1) ++ id ++
          Seq[BigInt](
            stage,
            32,
            bindings,
            bindings + 2048,
            0,
            images,
            images + 128,
            0,
            samplers,
            0,
            samplers + 64,
            0,
            BigInt("ffffffff", 16)
          ) ++ maps,
        32
      )
      for (slot <- 0 until 32)
        words(
          bindings + slot * 64,
          Seq[BigInt](BigInt("47584202", 16), 64, 1) ++ id ++
            Seq[BigInt](stage, api(slot), 0, 0, 1, 0),
          16
        )
      // Actual immutable GXI1/GXL1/GXS1; one R32UI texel at the end of a line.
      words(
        images,
        Seq[BigInt](BigInt("47584901", 16), 128, 1) ++ id ++
          Seq[BigInt](
            0,
            0,
            TextureImageFormat.id("R32UI"),
            0,
            0,
            1,
            1,
            1,
            1,
            allocation,
            allocation + 256,
            0,
            1,
            levels,
            levels + 128,
            0,
            0
          ),
        32
      )
      words(
        levels,
        Seq[BigInt](BigInt("47584c01", 16), 128, 1) ++ id ++
          Seq[BigInt](0, 0, 0, allocation, allocation + 256, 0, allocation + 60, 1, 1, 1, 1, 4, 0, 0, 0, 0, 0, 0, 4),
        32
      )
      words(
        samplers,
        Seq[BigInt](BigInt("47585301", 16), 64, 1) ++ id ++ Seq[BigInt](0, 0, 0, 0, 0, 0, 0, 0x41700000, 0, 3),
        16
      )
      words(packet, Seq[BigInt](BigInt("47585101", 16), 64, 1) ++ id ++ Seq.fill[BigInt](6)(0), 16)
      put(allocation + 60, value); context()
    }
    def clear(): Unit = {
      d.io.busy.expect(false.B); d.io.clearParameters.poke(true.B); tick(); d.io.clearParameters.poke(false.B)
    }
    def issue(
        fn: Int,
        left: BigInt,
        right: BigInt,
        field: Int = 0,
        param: Boolean = false,
        active: Option[BigInt] = None
    ): Unit = {
      context(); zero(d.io.in.bits); val q = d.io.in.bits
      q.decode.instruction.poke(instruction(fn, field, param).U); q.decode.warpId.poke(1.U)
      q.decode.pc.poke(0x200.U)
      q.decode.activeMask.poke(active.getOrElse((BigInt(1) << q.decode.activeMask.getWidth) - 1).U)
      q.rs1Data.poke(left.U); q.rs2Data.poke(right.U)
      d.io.in.valid.poke(true.B); until(d.io.in.ready.peek().litToBoolean); tick(); d.io.in.valid.poke(false.B)
    }
    def finish(expected: BigInt, success: Boolean = true, hardFault: Boolean = false): Unit = {
      until(d.io.commit.valid.peek().litToBoolean); d.io.commit.bits.data.expect(expected.U)
      d.io.commit.bits.writeRd.expect(success.B)
      if (newMode) d.io.hardFault.get.expect(hardFault.B)
      assert(memory.pending.isEmpty && memory.reply.isEmpty)
      val held = d.io.commit.bits.peek().litValue
      for (_ <- 0 until 3) { tick(); assert(d.io.commit.bits.peek().litValue == held) }
      d.io.commit.ready.poke(true.B); tick(); d.io.commit.ready.poke(false.B); d.io.busy.expect(false.B)
    }
    def parameters(sample: Boolean): Unit = {
      val words = Seq[BigInt](if (sample) 0x3f000000 else 0, if (sample) 0x3f000000 else 0) ++ Seq.fill[BigInt](14)(0)
      parameters(words)
    }
    def parameters(words: Seq[BigInt]): Unit = {
      for (pair <- 0 until 8) {
        val before = memory.seen.size; issue(3, words(pair * 2), words(pair * 2 + 1), pair, true)
        finish(0); assert(memory.seen.size == before, "parameter operation accessed memory")
      }
    }
  }
  for (stage <- 0 until 6)
    it should s"execute real sample/fetch/size with API95 mapped to slot17 and API17 to slot31 stage=$stage" in {
      simulate(
        new NativeShaderTextureUnit(GpuConfig(), stage = stage, uniformAvailable = true, sixStageTexture = true)
      ) { d =>
        val t = new Driver(d, stage); t.install(); t.clear()
        for (mode <- Seq(4, 5, 6)) {
          t.parameters(mode == 4); val before = t.memory.seen.size
          t.issue(mode, 95, if (mode == 4) BigInt(1) else BigInt(0)); t.finish(if (mode == 6) BigInt(1) else value)
          val reads = t.memory.seen.drop(before).map(_.address)
          assert(reads.contains(bindings + 17 * 64), s"API95 did not reach checked slot17: $reads")
          assert(!reads.contains(bindings + (95 & 31) * 64), "API unit was narrowed before map lookup")
          t.issue(mode, 17, if (mode == 4) BigInt(1) else BigInt(0)); t.finish(if (mode == 6) BigInt(1) else value)
          assert(t.memory.seen.exists(_.address == bindings + 31 * 64), "private slot31 was lost")
        }
        // Use one physical unit for strict, bounded and strict draws. Both
        // root markers are private. The API namespace and bindings stay fixed.
        val magic = t.memory.word(root)
        val outside = BigInt("ffffffff", 16) +: Seq.fill[BigInt](15)(0)
        def miss(bounded: Boolean): Unit = {
          // Force a cold level lookup even after a hit on the same resource.
          d.io.invalidate.poke(true.B)
          t.clear()
          d.io.invalidate.poke(false.B)
          t.parameters(outside)
          val before = t.memory.seen.size
          t.issue(5, 95, 0)
          t.finish(0, success = bounded, hardFault = !bounded)
          val reads = t.memory.seen.drop(before).map(_.address)
          assert(reads.contains(bindings + 17 * 64) && reads.contains(levels))
          assert(reads.forall(_ < allocation), s"stage=$stage outside fetch read data: $reads")
        }
        miss(bounded = false)
        t.put(root, magic | 128)
        t.put(root + 8, 129)
        miss(bounded = true)
        val identityWord = bindings + 17 * 64 + 12
        val original = t.memory.word(identityWord)
        t.put(identityWord, original + 1)
        val before = t.memory.seen.size
        t.issue(5, 95, 0)
        t.finish(0, success = false, hardFault = true)
        assert(t.memory.seen.drop(before).forall(_.address < images))
        t.put(identityWord, original)
        t.clear()
        t.parameters(sample = false)
        t.issue(5, 95, 0)
        t.finish(value)
        t.issue(6, 17, 0)
        t.finish(1)
        t.parameters(sample = true)
        t.issue(4, 95, 1)
        t.finish(value)
        t.put(root, magic)
        t.put(root + 8, 1)
        miss(bounded = false)
        // Invalid stage, old magic, namespace mismatch and reserved high bits
        // fail in the REAL root reader before any selected binding/data request.
        for (
          (word, bad) <- Seq(
            0 -> BigInt("47585201", 16),
            0 -> (magic | 128),
            2 -> BigInt(129),
            6 -> BigInt((stage + 1) % 6),
            18 -> BigInt(0),
            19 -> (maps.head | (BigInt(1) << 31))
          )
        ) {
          val old = t.memory.word(root + word * 4); t.put(root + word * 4, bad); t.clear();
          val before = t.memory.seen.size
          t.issue(6, 95, 0); t.finish(0, success = false, hardFault = true)
          assert(t.memory.seen.drop(before).forall(r => r.address == root || r.address == root + 64))
          t.put(root + word * 4, old)
        }
        t.clear(); t.issue(6, 96, 0); t.finish(0, success = false, hardFault = true)
        t.clear(); t.issue(6, 95, 0); t.finish(1)
      }
    }
  for (stage <- 0 until 3) it should s"keep the old dialect rejecting new resource selector stage=$stage" in {
    simulate(new NativeShaderTextureUnit(GpuConfig(), stage = stage)) { d =>
      val t = new Driver(d, stage, false); t.install(); t.issue(6, 95, 0); t.finish(0, success = false)
      assert(t.memory.seen.isEmpty, "old dialect read a GXR2 root")
    }
  }
  it should "sample and gather checked cube arrays and return the cube count at either mip" in {
    val config = GpuConfig(lanes = 4, warps = 2)
    simulate(new NativeShaderTextureUnit(config, stage = 1, sixStageTexture = true)) { d =>
      val t = new Driver(d, 1); t.install(); t.clear()
      val target = TextureImageTarget.cubeArray
      val cubes = 3
      val faces = 6 * cubes
      val pitch = 64
      val mip = allocation + faces * pitch
      val end = mip + faces * pitch
      t.put(bindings + 17 * 64 + 11 * 4, target)
      for (
        (word, data) <- Seq[(Int, BigInt)](
          7 -> target,
          10 -> 1,
          11 -> 2,
          12 -> 2,
          14 -> cubes,
          16 -> end,
          20 -> (levels + 256)
        )
      ) t.put(images + word * 4, data)
      val identityWords = Seq[BigInt](7, 11, 13)
      for (level <- 0 to 1) {
        val n = 2 >> level
        val base = if (level == 0) allocation else mip
        t.words(
          levels + 128 * level,
          Seq[BigInt](0x47584c01, 128, 1) ++ identityWords ++
            Seq[BigInt](level, target, level, allocation, end, 0, base, n, n, 1, cubes, 4 * n, 0, 0, 0, pitch, 0, 0, 4),
          32
        )
        for (face <- 0 until faces; texel <- 0 until n * n)
          t.put(base + face * pitch + texel * 4, 256 * (level + 1) + face * 8 + texel)
      }
      t.put(samplers + 7 * 4, 2) // Nearest texel, nearest mip.
      for (level <- 0 to 1; component <- 0 to 2) {
        val before = t.memory.seen.size
        t.issue(6, 95, level, component); t.finish(if (component == 2) cubes else 2 >> level)
        assert(t.memory.seen.drop(before).forall(_.address < allocation))
      }
      val one = BigInt(0x3f800000)
      t.parameters(Seq[BigInt](one, 0, 0, one) ++ Seq.fill[BigInt](12)(0))
      val face = 6 // Cube 1, +X face.
      for ((texel, tap) <- Seq(2, 3, 1, 0).zipWithIndex) {
        val before = t.memory.seen.size
        t.issue(28, 95, 0, tap); t.finish(256 + face * 8 + texel)
        assert(
          t.memory.seen.drop(before).filter(_.address >= allocation).map(_.address).distinct ==
            Seq(allocation + face * pitch)
        )
      }
      t.issue(4, 95, 1); t.finish(256 + face * 8 + 3)
      // Only Z varies across the quad. Projecting its derivative onto +X gives lambda 1.
      t.issue(3, BigInt(0x40000000), one, 1, param = true, active = Some(BigInt(10))); t.finish(0)
      t.issue(4, 95, 0); t.finish(512 + face * 8)
    }
  }
  it should "sample checked compressed mips at NPOT edges and drain rejected or faulting blocks" in {
    val config = GpuConfig(lanes = 4, warps = 2)
    simulate(new NativeShaderTextureUnit(config, stage = 1, sixStageTexture = true)) { d =>
      val t = new Driver(d, 1)
      t.install()
      val target = TextureImageTarget.image2D
      val binding = bindings + 17 * 64
      val secondMip = allocation + 128
      val firstLine = allocation + 64
      val firstAstcBlock = firstLine + 32
      val lastEtcBlock = firstLine + 16
      val identityWords = Seq[BigInt](7, 11, 13)
      t.put(binding + 10 * 4, 0)
      t.put(samplers + 7 * 4, 2) // Nearest texel, nearest mip.

      def fp32(value: Double): BigInt = BigInt(java.lang.Float.floatToRawIntBits(value.toFloat) & 0xffffffffL)
      def srgb(value: Int): BigInt = {
        val encoded = value / 255.0
        fp32(if (encoded <= 0.04045) encoded / 12.92 else math.pow((encoded + 0.055) / 1.055, 2.4))
      }
      def astc(address: BigInt, red: Int): Unit =
        Seq[BigInt](0xfffffdfcL, 0xffffffffL, red, 0xffff0000L).zipWithIndex.foreach { case (word, index) =>
          t.put(address + 4 * index, word)
        }
      def image(format: Int, astcFootprint: Boolean): Unit = {
        val blockBytes = if (astcFootprint) 16 else 8
        val end = secondMip + (if (astcFootprint) blockBytes else 2 * blockBytes)
        t.words(
          images,
          Seq[BigInt](0x47584901, 128, 1) ++ identityWords ++
            Seq[BigInt](0, target, format, 0, 1, 11, 5, 1, 1, allocation, end, 0, 1, levels, levels + 256, 0, 0),
          32
        )
        for (mip <- 0 to 1) {
          val base = if (mip == 0) allocation else secondMip
          t.words(
            levels + 128 * mip,
            Seq[BigInt](0x47584c01, 128, 1) ++ identityWords ++
              Seq[BigInt](
                mip,
                target,
                mip,
                allocation,
                end,
                0,
                base,
                11 >> mip,
                5 >> mip,
                1,
                1,
                64,
                0,
                0,
                0,
                0,
                0,
                if (astcFootprint) 0 else 1,
                blockBytes,
                0,
                0,
                0,
                if (astcFootprint) 5 else 0,
                if (astcFootprint) 4 else 0
              ),
            32
          )
        }
      }
      def invalidate(): Unit = {
        d.io.invalidate.poke(true.B); t.tick(); d.io.invalidate.poke(false.B)
      }
      def parameters(lod: Int): Unit = {
        t.clear()
        val coords = Seq[BigInt](fp32(0.97), fp32(0.96), 0, 0, 0, fp32(lod))
        t.parameters(coords.padTo(16, BigInt(0)))
      }
      def sample(expected: BigInt, line: BigInt): Unit = {
        val before = t.memory.seen.size
        t.issue(4, 95, 1)
        t.finish(expected)
        assert(t.memory.seen.drop(before).filter(_.address >= allocation).map(_.address).toSet == Set(line))
      }

      image(TextureImageFormat.id("COMPRESSED_SRGB8_ALPHA8_ASTC_5x4_KHR"), astcFootprint = true)
      astc(firstAstcBlock, 0x8080)
      astc(secondMip, 0x4040)
      parameters(0)
      sample(srgb(0x80), firstLine)
      parameters(1)
      sample(srgb(0x40), secondMip)

      t.put(levels + 128 + 28 * 4, 4)
      invalidate(); parameters(1)
      val beforeInvalid = t.memory.seen.size
      t.issue(4, 95, 1); t.finish(0, success = false, hardFault = true)
      assert(t.memory.seen.drop(beforeInvalid).forall(_.address < allocation))
      t.put(levels + 128 + 28 * 4, 5)
      t.put(secondMip, 0) // The malformed block supplies the ASTC error color after its data read.
      invalidate(); parameters(1)
      val beforeMalformed = t.memory.seen.size
      t.issue(4, 95, 1); t.finish(fp32(1))
      assert(t.memory.seen.drop(beforeMalformed).exists(_.address == secondMip))
      astc(secondMip, 0x4040)

      invalidate(); parameters(0)
      t.memory.holdResponseAt = Set(firstLine)
      t.memory.faultAt = Set(firstLine)
      t.issue(4, 95, 1)
      t.until(t.memory.pending.exists(_.address == firstLine))
      for (_ <- 0 until 4) { t.tick(); d.io.commit.valid.expect(false.B) }
      t.memory.holdResponseAt = Set.empty
      t.finish(0, success = false, hardFault = true)
      t.memory.faultAt = Set.empty
      invalidate(); parameters(0)
      sample(srgb(0x80), firstLine)

      image(TextureImageFormat.id("SRGB8_ETC2"), astcFootprint = false)
      t.put(lastEtcBlock, 0); t.put(lastEtcBlock + 4, 0)
      t.put(secondMip + 8, 0); t.put(secondMip + 12, 0)
      invalidate(); parameters(0)
      sample(srgb(2), firstLine) // ETC individual mode, base zero, selector zero and modifier +2.
      parameters(1)
      sample(srgb(2), secondMip)
    }
  }
  it should "fetch a checked multisample array by layer and explicit sample and query its size" in {
    val config = GpuConfig(lanes = 4, warps = 2)
    simulate(new NativeShaderTextureUnit(config, stage = 1, sixStageTexture = true)) { d =>
      val t = new Driver(d, 1); t.install(); t.clear()
      val target = TextureImageTarget.array2DMS
      val samples = 4
      val layers = 2
      val samplePitch = 64
      val layerPitch = samples * samplePitch
      val base = allocation + 64
      val end = base + layerPitch + 3 * samplePitch + 20
      t.put(bindings + 17 * 64 + 11 * 4, target)
      for ((word, data) <- Seq[(Int, BigInt)](7 -> target, 11 -> 2, 12 -> 2, 14 -> layers, 16 -> end))
        t.put(images + word * 4, data)
      t.words(
        levels,
        Seq[BigInt](
          0x47584c01,
          128,
          1,
          7,
          11,
          13,
          0,
          target,
          0,
          allocation,
          end,
          0,
          base,
          2,
          2,
          1,
          layers,
          12,
          0,
          0,
          0,
          layerPitch,
          0,
          0,
          4,
          0,
          0,
          0,
          0,
          0,
          samples,
          samplePitch
        ),
        32
      )
      for (layer <- 0 until layers; sample <- 0 until samples) {
        val plane = base + layer * layerPitch + sample * samplePitch
        val color = BigInt(0x5000 + layer * 256 + sample)
        t.put(plane + 16, color)
        t.parameters(Seq[BigInt](1, 1, 0, layer, 0, 0, sample) ++ Seq.fill[BigInt](9)(0))
        val before = t.memory.seen.size
        t.issue(29, 95, 0); t.finish(color)
        assert(t.memory.seen.drop(before).filter(_.address >= allocation).map(_.address).distinct == Seq(plane))
      }
      for (component <- 0 to 2) {
        val before = t.memory.seen.size
        t.issue(6, 95, 0, component); t.finish(2)
        assert(t.memory.seen.drop(before).forall(_.address < allocation))
      }
      for ((layer, sample, op, unit) <- Seq((1, 4, 29, 95), (2, 0, 29, 95), (1, 0, 5, 95), (0, 0, 29, 17))) {
        t.parameters(Seq[BigInt](1, 1, 0, layer, 0, 0, sample) ++ Seq.fill[BigInt](9)(0))
        val before = t.memory.seen.size
        t.issue(op, unit, 0); t.finish(0, success = false, hardFault = true)
        assert(t.memory.seen.drop(before).forall(_.address < allocation))
      }
    }
  }
  it should "filter, gather and query size with a checked depth comparison binding" in {
    val config = GpuConfig(lanes = 4, warps = 2)
    simulate(new NativeShaderTextureUnit(config, stage = 1, sixStageTexture = true)) { d =>
      val t = new Driver(d, 1); t.install(); t.clear()
      val target = TextureImageTarget.array2D
      val rowPitch = 64
      val layerPitch = 2 * rowPitch
      val lastLayer = allocation + layerPitch
      val end = lastLayer + rowPitch + 4
      val binding = bindings + 17 * 64
      t.put(binding + 10 * 4, 0)
      t.put(binding + 11 * 4, target)
      for (
        (word, data) <- Seq[(Int, BigInt)](
          7 -> target,
          8 -> TextureImageFormat.id("DEPTH_COMPONENT16"),
          11 -> 2,
          12 -> 2,
          14 -> 2,
          16 -> end
        )
      ) t.put(images + word * 4, data)
      for (
        (word, data) <- Seq[(Int, BigInt)](
          7 -> target,
          10 -> end,
          12 -> allocation,
          13 -> 2,
          14 -> 2,
          16 -> 2,
          17 -> rowPitch,
          21 -> layerPitch,
          24 -> 2
        )
      ) t.put(levels + word * 4, data)
      t.put(samplers + 7 * 4, 1)
      t.put(samplers + 8 * 4, 1)
      t.put(samplers + 14 * 4, 1)
      t.put(samplers + 15 * 4, 1)
      t.put(lastLayer, BigInt(0xc0004000L))
      t.put(lastLayer + rowPitch, BigInt(0x4000c000L))
      val parameters = Seq[BigInt](0x3f000000, 0x3f000000, 0, 0x3f800000, 0x3f000000) ++ Seq.fill[BigInt](11)(0)
      t.parameters(parameters)

      val beforeFilter = t.memory.seen.size
      t.issue(4, 95, 5); t.finish(0x3f000000)
      val filtered = t.memory.seen.drop(beforeFilter).filter(_.address >= allocation).map(_.address).toSet
      assert(filtered == Set(lastLayer, lastLayer + rowPitch), "comparison filtering read outside the selected layer")

      for ((expected, tap) <- Seq[BigInt](0x3f800000, 0, 0x3f800000, 0).zipWithIndex) {
        val before = t.memory.seen.size
        t.issue(28, 95, 4, tap)
        withClue(s"depth comparison tap $tap") { t.finish(expected) }
        val texels = t.memory.seen.drop(before).filter(_.address >= allocation).map(_.address)
        assert(texels.nonEmpty && texels.forall(a => a == lastLayer || a == lastLayer + rowPitch))
      }
      val beforeSize = t.memory.seen.size
      for (component <- 0 until 3) { t.issue(6, 95, 0, component); t.finish(2) }
      assert(t.memory.seen.drop(beforeSize).forall(_.address < allocation))

      t.put(samplers + 14 * 4, 0)
      d.io.invalidate.poke(true.B); t.tick(); d.io.invalidate.poke(false.B)
      t.clear(); t.parameters(parameters)
      val beforeMismatch = t.memory.seen.size
      t.issue(28, 95, 4, 0); t.finish(0, success = false, hardFault = true)
      t.issue(4, 95, 5); t.finish(0, success = false, hardFault = true)
      assert(t.memory.seen.drop(beforeMismatch).forall(_.address < allocation))
    }
  }
  it should "execute checked border sampling and gather from the retained color record" in {
    val config = GpuConfig(lanes = 4, warps = 2)
    simulate(new NativeShaderTextureUnit(config, stage = 1, sixStageTexture = true)) { d =>
      val t = new Driver(d, 1); t.install()
      val handle = 34
      val sampler = samplers + handle * 64
      t.put(bindings + 17 * 64 + 9 * 4, handle)
      t.put(root + 16 * 4, sampler + 128)
      t.put(images + 8 * 4, TextureImageFormat.id("RGBA8UI"))
      t.put(allocation + 60, BigInt(0x55443322))
      t.words(
        sampler,
        Seq[BigInt](
          0x47585302,
          128,
          1,
          7,
          11,
          13,
          handle,
          0,
          0,
          3,
          1,
          0,
          0,
          0,
          0,
          0,
          0x3e800000,
          0x3f000000,
          0x3f400000,
          0x3f800000,
          260,
          17,
          26,
          255
        ),
        32
      )

      def coordinates(s: BigInt): Unit =
        t.parameters(Seq[BigInt](s, 0x3f000000) ++ Seq.fill[BigInt](14)(0))

      t.clear(); coordinates(BigInt(0xbf400000L)); val nearestStart = t.memory.seen.size
      t.issue(4, 95, 1); t.finish(255)
      val nearestReads = t.memory.seen.drop(nearestStart).map(_.address)
      assert(nearestReads.filter(a => a >= samplers && a < allocation).distinct == Seq(sampler, sampler + 64))
      assert(nearestReads.forall(_ < allocation))

      coordinates(0)
      for ((red, tap) <- Seq(255, 34, 34, 255).zipWithIndex) {
        t.issue(28, 95, 0, tap); t.finish(red)
      }

      t.put(bindings + 17 * 64 + 10 * 4, 0)
      t.put(images + 8 * 4, TextureImageFormat.id("RGBA8"))
      t.put(allocation + 60, BigInt(0xff))
      t.put(sampler + 7 * 4, 1); t.put(sampler + 8 * 4, 1)
      d.io.invalidate.poke(true.B); t.tick(); d.io.invalidate.poke(false.B)
      t.clear(); coordinates(0); val linearStart = t.memory.seen.size
      t.issue(4, 95, 1); t.finish(BigInt(0x3f202020))
      assert(t.memory.seen.drop(linearStart).filter(_.address >= allocation).map(_.address).distinct == Seq(allocation))

      t.put(images + 8 * 4, TextureImageFormat.id("RGB9_E5"))
      t.put(sampler + 7 * 4, 0); t.put(sampler + 8 * 4, 0)
      t.put(sampler + 16 * 4, BigInt(0x47800000L)); t.put(sampler + 17 * 4, BigInt(0x80000000L))
      t.put(sampler + 18 * 4, BigInt(0x3ebd70a4L))
      d.io.invalidate.poke(true.B); t.tick(); d.io.invalidate.poke(false.B)
      t.clear(); coordinates(BigInt(0xbf400000L)); val sharedExponentStart = t.memory.seen.size
      for ((expected, component) <- Seq[BigInt](0x477f8000, 0, 0x3ebd70a4, 0x3f800000).zipWithIndex) {
        t.issue(4, 95, 1, component); t.finish(expected)
      }
      assert(t.memory.seen.drop(sharedExponentStart).forall(_.address < allocation))

      t.put(root + 16 * 4, sampler + 64)
      t.clear(); coordinates(0); val truncatedStart = t.memory.seen.size
      t.issue(4, 95, 1); t.finish(0, success = false, hardFault = true)
      assert(t.memory.seen.drop(truncatedStart).forall(r => r.address != sampler + 64 && r.address < allocation))
    }
  }
  it should "select checked sampler arrays before issuing any texture read" in {
    val config = GpuConfig(lanes = 4, warps = 2)
    simulate(new NativeShaderTextureUnit(config, stage = 1, sixStageTexture = true)) { d =>
      val t = new Driver(d, 1); t.install()
      val fn = SixStageTextureResources.arraySelectFunction
      val group = 94 | (2 << 7)
      val fullGroup = 80 | (16 << 7)
      t.issue(fn, 1, group); t.finish(95)
      t.issue(fn, 15, fullGroup); t.finish(95)
      for (
        (index, descriptor) <- Seq(
          BigInt(0) -> group,
          BigInt(2) -> group,
          BigInt(0xffffffffL) -> group,
          BigInt(16) -> fullGroup,
          BigInt(15) -> (81 | (16 << 7)),
          BigInt(1) -> (group | (1 << 12)),
          BigInt(1) -> (95 | (2 << 7)),
          BigInt(0) -> 95
        )
      ) {
        t.issue(fn, index, descriptor); t.finish(0, success = false, hardFault = true)
      }

      def vectorSelect(indices: Seq[Int], mask: Int, succeeds: Boolean, descriptor: Int = group): Unit = {
        t.context(); zero(d.io.vectorIn.bits); val q = d.io.vectorIn.bits
        val encoded = BigInt(fn) << 26 | BigInt(1) << 25 | BigInt(6) << 20 | BigInt(5) << 15 | BigInt(10) << 7 | 0x2b
        q.issued.decode.instruction.poke(encoded.U); q.issued.decode.warpId.poke(1.U)
        q.issued.decode.activeMask.poke(15.U); q.executionMask.poke(mask.U)
        q.issued.vs1Data.zip(indices).foreach { case (lane, index) => lane.poke(index.U) }
        q.issued.vs2Data.foreach(_.poke(descriptor.U))
        q.issued.oldVdData.foreach(_.poke(73.U))
        d.io.vectorIn.valid.poke(true.B); t.until(d.io.vectorIn.ready.peek().litToBoolean)
        t.tick(); d.io.vectorIn.valid.poke(false.B)
        t.until(d.io.vectorCommit.valid.peek().litToBoolean)
        d.io.hardFault.get.expect((!succeeds).B)
        d.io.vectorCommit.bits.writesVd.expect(succeeds.B)
        for (lane <- 0 until 4) {
          val expected = if (!succeeds) 0 else if ((mask & (1 << lane)) != 0) 95 else 73
          d.io.vectorCommit.bits.writeback.data(lane).expect(expected.U)
        }
        d.io.vectorCommit.ready.poke(true.B); t.tick(); d.io.vectorCommit.ready.poke(false.B)
        d.io.busy.expect(false.B)
      }
      vectorSelect(Seq(1, 1, 1, 1), 15, succeeds = true)
      vectorSelect(Seq(15, 15, 15, 15), 15, succeeds = true, descriptor = fullGroup)
      vectorSelect(Seq(1, 0, 1, 0), 5, succeeds = true)
      vectorSelect(Seq(1, 0, 1, 0), 15, succeeds = false)
      assert(t.memory.seen.isEmpty)
      t.parameters(sample = false); t.issue(5, 95, 0); t.finish(value)
      assert(t.memory.seen.exists(_.address == bindings + 17 * 64))
    }
  }
  it should "execute checked compute sampler selection from a protected root and reuse the legacy dialect" in {
    val config = GpuConfig(lanes = 4, warps = 2, l2Sets = 8, l2Ways = 2)
    simulate(
      new GpuSystem(
        config,
        numComputeUnits = 2,
        transactionsPerCu = 16,
        enableUnifiedCommands = true,
        computeTextureAvailable = true,
        checkedComputeTextures = true,
        instructionCacheSets = 4,
        instructionCacheWays = 1,
        vectorCacheSets = 4,
        vectorCacheWays = 1
      )
    ) { d =>
      zero(d.io); d.reset.poke(true.B); d.clock.step(2); d.reset.poke(false.B)
      val memory = new Memory(
        d.io.memoryRequest.bits,
        d.io.memoryResponse.bits,
        d.io.memoryRequest.valid,
        d.io.memoryRequest.ready,
        d.io.memoryResponse.valid,
        d.io.memoryResponse.ready
      )
      val data = NativeTextureFetchTestData; val firstSlot = 4; val lastSlot = 17
      val firstValue = BigInt("2468ace0", 16); val sentinel = BigInt("a5a5a5a5", 16)
      val pteRoot = BigInt(0x400000); val leafTable = pteRoot + 4096
      val physicalOffset = BigInt(0x800000); val kernarg = BigInt(0x3c0000)
      memory.putWord(pteRoot, (leafTable >> 12 << 10) | 1)
      def map(at: BigInt, writable: Boolean = false): BigInt = {
        val physical = at + physicalOffset
        memory.putWord(leafTable + (at >> 12) * 4, (physical >> 12 << 10) | (if (writable) 0xc7 else 0x43))
        physical
      }
      val put = (at: BigInt, word: BigInt) => memory.putWord(map(at), word)
      val byte = (at: BigInt, word: Int) => memory.bytes(map(at)) = word
      d.io.graphicsDrained.poke(true.B)
      d.io.trap.foreach(_.ready.poke(true.B))
      d.io.vectorSatp.poke(((BigInt(1) << 31) | (pteRoot >> 12)).U)
      val traps = scala.collection.mutable.ArrayBuffer.empty[(BigInt, BigInt, BigInt)]
      def tick(): Unit = {
        memory.drive()
        memory.capture()
        d.io.trap.foreach { trap =>
          if (trap.valid.peek().litToBoolean)
            traps += ((trap.bits.cause.peek().litValue, trap.bits.pc.peek().litValue, trap.bits.tval.peek().litValue))
        }
        d.clock.step()
      }
      def until(what: String)(ready: => Boolean): Unit = {
        val start = memory.cycle
        while (!ready && memory.cycle - start < 15000) tick()
        assert(ready, s"$what stalled after ${memory.cycle - start} cycles")
      }
      case class Kernel(
          version: Int = 2,
          arrayIndex: Option[Int] = None,
          vector: Boolean = false,
          rootFault: Boolean = false,
          texelFault: Boolean = false,
          bounded: Boolean = false,
          outside: Boolean = false
      )
      val kernels = Seq(
        Kernel(version = 1),
        Kernel(),
        Kernel(arrayIndex = Some(0)),
        Kernel(arrayIndex = Some(15), vector = true),
        Kernel(arrayIndex = Some(7), vector = true),
        Kernel(arrayIndex = Some(16)),
        Kernel(arrayIndex = Some(0), rootFault = true),
        Kernel(arrayIndex = Some(15), texelFault = true),
        Kernel(arrayIndex = Some(0), vector = true),
        Kernel(version = 1, bounded = true, outside = true),
        Kernel(arrayIndex = Some(15), vector = true, bounded = true, outside = true),
        Kernel(arrayIndex = Some(0), bounded = true, texelFault = true),
        Kernel(arrayIndex = Some(0), vector = true, bounded = true),
        Kernel(outside = true),
        Kernel(version = 1)
      )
      def addi(rd: Int, rs: Int, immediate: Int): BigInt =
        BigInt(immediate & 0xfff) << 20 | BigInt(rs << 15 | rd << 7 | 0x13)
      def splat(vd: Int, rs: Int): BigInt = BigInt(0x17) << 26 | BigInt(1 << 25 | rs << 15 | 4 << 12 | vd << 7 | 0x57)
      def textureWord(vector: Boolean, fn: Int, rd: Int, lhs: Int, rhs: Int, field: Int = 0): BigInt =
        (if (vector) BigInt(fn) << 26 | BigInt(1 << 25 | 0x2b) else BigInt(fn) << 25 | BigInt(0x0b)) |
          BigInt(rhs << 20 | lhs << 15 | field << 12 | rd << 7)

      for ((job, index) <- kernels.zipWithIndex) {
        val checked = job.version == 2
        val invalidIndex = job.arrayIndex.exists(_ >= 16)
        val unbound = job.arrayIndex.contains(7)
        val failed = invalidIndex || unbound || job.rootFault || job.texelFault || (job.outside && !job.bounded)
        val first = job.arrayIndex.contains(0)
        val unit = if (!checked) lastSlot else if (first) 80 else 95
        val pc = 0x1000 + index * 256
        val offset = BigInt(index * 0x40000)
        val address = data.root + offset
        val argument = kernarg + index * 4096
        val output = map(argument, writable = true)
        data.roots(put, stage = 2, offset = offset)
        def bind(slot: Int, api: Int, texel: BigInt): NativeTextureFetchTestData.View = {
          val view = data.install(
            put,
            byte,
            slot,
            format = TextureImageFormat.id("R32UI"),
            stage = 2,
            raw = texel,
            offset = offset
          )
          if (checked) {
            put(data.bindings + offset + slot * 64, SixStageTextureResources.bindingMagic)
            put(data.bindings + offset + slot * 64 + 7 * 4, api)
            put(address + (19 + slot / 4) * 4, BigInt(api) << (7 * (slot % 4)))
          }
          view
        }
        val lastView = bind(lastSlot, 95, value)
        val firstView = if (checked) Some(bind(firstSlot, 80, firstValue)) else None
        val original = if (first) firstView.get else lastView
        assert((original.address >> 12) != (argument >> 12))
        val texelLine = (original.address + physicalOffset) & ~BigInt(63)
        val rootLine = address + physicalOffset
        val magic = if (checked) SixStageTextureResources.rootMagic else ShaderTextureRootLayout.magic
        put(address, if (job.bounded) magic | 128 else magic)
        put(address + 8, if (job.bounded) 129 else 1)
        if (checked) put(address + 18 * 4, (BigInt(1) << firstSlot) | (BigInt(1) << lastSlot))
        val setup = job.arrayIndex
          .map { i =>
            val descriptor = 80 | (16 << 7)
            val operands = Seq(addi(6, 0, i), BigInt(0x13b7), addi(7, 7, descriptor - 4096))
            val select = textureWord(job.vector, SixStageTextureResources.arraySelectFunction, 9, 6, 7)
            if (job.vector)
              Seq(BigInt(0xc1027057L)) ++ operands ++ Seq(splat(6, 6), splat(7, 7), select)
            else operands :+ select
          }
          .getOrElse(Seq(addi(9, 0, unit)))
        val coordinates = Seq(addi(10, 0, if (job.outside) 2 else 1)) ++
          (if (job.vector) Seq(splat(10, 10), splat(7, 0)) else Seq.empty)
        val zeroOperand = if (job.vector) 7 else 0
        val parameters = (0 until 8).map { pair =>
          val coordinate = if (pair == 0) 10 else zeroOperand
          textureWord(job.vector, 3, 0, coordinate, coordinate, pair)
        }
        val read = textureWord(job.vector, 5, 5, 9, zeroOperand)
        val store = if (job.vector) BigInt(0x0200e2a7) else BigInt(0x0050a023)
        (setup ++ coordinates ++ parameters ++ Seq(read, store, BigInt(0x30500073))).zipWithIndex.foreach {
          case (word, i) => memory.putWord(pc + i * 4, word)
        }
        val localItems = if (job.vector) 4 else 1
        for (i <- 0 until localItems) memory.putWord(output + 4 * i, sentinel)
        val faultLine = if (job.rootFault) Some(rootLine + 64) else if (job.texelFault) Some(texelLine) else None
        memory.faultAt = faultLine.toSet
        memory.holdResponseAt ++= faultLine
        val command = d.io.gpuCommand.bits; zero(command)
        command.commandId.poke(7.U); command.opcode.poke(GpuCommandOpcode.kernel)
        command.launch.kernelPc.poke(pc.U); command.launch.kernargAddress.poke(argument.U)
        command.launch.gridSize.foreach(_.poke(1.U)); command.launch.localSize.foreach(_.poke(1.U))
        command.launch.localSize(0).poke(localItems.U)
        val texture = command.computeTexture.get; texture.enabled.poke(true.B)
        texture.resources.version.poke(job.version.U); texture.resources.address.poke(address.U);
        identity(texture.identity)
        val oldTraps = traps.size
        val oldRequests = memory.seen.size
        d.io.gpuCommand.valid.poke(true.B); until("compute texture command")(d.io.gpuCommand.ready.peek().litToBoolean)
        tick(); d.io.gpuCommand.valid.poke(false.B); zero(command)
        faultLine.foreach { line =>
          until("held physical texture read")(memory.pending.exists(_.address == line))
          for (_ <- 0 until 8) { d.io.gpuCompletion.valid.expect(false.B); tick() }
          memory.holdResponseAt -= line
        }
        until("compute texture completion")(d.io.gpuCompletion.valid.peek().litToBoolean)
        val faults = traps.drop(oldTraps)
        val expectedFaults = if (failed) Seq(BigInt(5)) else Seq.empty
        withClue(
          s"$job faults=$faults argument=$argument recent=${memory.seen.takeRight(8)} "
        ) {
          assert(faults.map(_._1).toSeq == expectedFaults)
          d.io.gpuCompletion.bits.success.expect((!failed).B)
        }
        val reads = memory.seen.drop(oldRequests).filterNot(_.write).map(_.address)
        assert(reads.contains(rootLine) == !invalidIndex)
        assert(reads.contains(rootLine + 64) == !invalidIndex)
        if (unbound || invalidIndex || job.rootFault)
          assert(
            reads
              .forall(a => a < data.bindings + offset + physicalOffset || a >= data.samplers + offset + physicalOffset)
          )
        assert(reads.contains(texelLine) == (!job.outside && (!failed || job.texelFault)))
        if (job.outside) assert(!reads.exists(a => (a >> 12) == (texelLine >> 12)))
        if (checked) {
          val other = if (first) lastView else firstView.get
          assert(!reads.contains((other.address + physicalOffset) & ~BigInt(63)))
        }
        for (i <- 0 until localItems)
          assert(
            memory.word(output + 4 * i) == (if (failed) sentinel else if (job.outside) BigInt(0) else original.raw)
          )
        d.io.gpuCompletion.ready.poke(true.B); tick(); d.io.gpuCompletion.ready.poke(false.B)
        until("texture and VM retirement")(d.io.vmContextIdle.peek().litToBoolean)
      }
    }
  }
  for (lateFault <- Seq(false, true))
    it should s"preserve held memory credit and distinguish pure cancel from late fault=$lateFault" in {
      simulate(new NativeShaderTextureUnit(GpuConfig(), stage = 4, uniformAvailable = true, sixStageTexture = true)) {
        d =>
          val t = new Driver(d, 4); t.install(); t.clear(); t.memory.holdRequests = true
          t.issue(2, packet, 95); t.until(d.io.memoryRequest.valid.peek().litToBoolean)
          val held = d.io.memoryRequest.bits.peek().litValue; d.io.cancel.poke(true.B)
          for (_ <- 0 until 4) {
            t.tick(); d.io.memoryRequest.valid.expect(true.B); assert(d.io.memoryRequest.bits.peek().litValue == held)
          }
          t.memory.holdResponses = true; t.memory.holdRequests = false; t.until(t.memory.pending.nonEmpty)
          if (lateFault) t.memory.faultAt = t.memory.pending.map(_.address).toSet
          t.memory.holdResponses = false; t.finish(0, success = false, hardFault = lateFault)
          d.io.cancel.poke(false.B); t.memory.faultAt = Set.empty; t.clear(); t.issue(6, 95, 0); t.finish(1)
      }
    }
}
