package opengpu.graphics

import chisel3._
import opengpu.config.GpuConfig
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
    def issue(fn: Int, left: BigInt, right: BigInt, field: Int = 0, param: Boolean = false): Unit = {
      context(); zero(d.io.in.bits); val q = d.io.in.bits
      q.decode.instruction.poke(instruction(fn, field, param).U); q.decode.warpId.poke(1.U)
      q.decode.pc.poke(0x200.U); q.decode.activeMask.poke("hffff".U); q.rs1Data.poke(left.U); q.rs2Data.poke(right.U)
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
        // Invalid stage, old magic, namespace mismatch and reserved high bits
        // fail in the REAL root reader before any selected binding/data request.
        for (
          (word, bad) <- Seq(
            0 -> BigInt("47585201", 16),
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
