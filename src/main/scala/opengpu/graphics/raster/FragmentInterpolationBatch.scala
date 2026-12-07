package opengpu.graphics

import chisel3._
import chisel3.util._
import opengpu.config.GpuConfig

/** The launch supplies the local invocation base. Shader operands select a component and an interpolation location. */
class FragmentInterpolationWarpRequest(config: GpuConfig) extends Bundle {
  val warp = UInt(config.warpIdWidth.W)
  val localInvocationBase = UInt(32.W)
  val mask = UInt(config.lanes.W)
  val mode = UInt(2.W)
  val components = Vec(config.lanes, UInt(7.W))
  val x = Vec(config.lanes, UInt(32.W))
  val y = Vec(config.lanes, UInt(32.W))
}

class FragmentInterpolationWarpReply(config: GpuConfig) extends Bundle {
  val warp = UInt(config.warpIdWidth.W)
  val status = UInt(2.W)
  val retired = UInt(config.lanes.W)
  val values = Vec(config.lanes, UInt(32.W))
}

class FragmentInterpolationCuPort(config: GpuConfig) extends Bundle {
  val request = Flipped(Decoupled(new FragmentInterpolationWarpRequest(config)))
  val reply = Decoupled(new FragmentInterpolationWarpReply(config))
  val cancel = Output(Bool())
}

/** A prepared fragment launch shades quads from one primitive. Retain its original coverage and edge values in local
  * invocation order. A shared evaluator services CU requests against that launch's records, then returns the complete
  * warp result to the requesting CU. Accepted work drains before the records can be reused.
  */
class FragmentInterpolationBatch(
    config: GpuConfig,
    p: VertexShaderStageConfig,
    g: GraphicsConfig,
    computeUnits: Int
) extends Module {
  private val capacity = config.lanes * config.warps
  private val quads = capacity / 4
  require(config.lanes >= 4 && config.lanes % 4 == 0 && capacity <= 255 && computeUnits > 0)
  private val addressWidth = math.max(1, log2Ceil(quads))
  private val cuWidth = math.max(1, log2Ceil(computeUnits))

  val io = IO(new Bundle {
    val capture = Flipped(Valid(new FragmentInterpolationQuad(p, g)))
    val clear = Input(Bool())
    val executing = Input(Bool())
    val cancel = Input(Bool())
    val invocations = Output(UInt(log2Ceil(capacity + 1).W))
    val busy = Output(Bool())
    val cu = Vec(computeUnits, new FragmentInterpolationCuPort(config))
  })

  private object Phase extends ChiselEnum {
    val idle, read, retain, bind, query, evaluate, release, reply = Value
  }
  private val phase = RegInit(Phase.idle)
  private val stored = RegInit(0.U(log2Ceil(quads + 1).W))
  private val primitive = Reg(new WindowPrimitive(p))
  private val samples = Reg(UInt(2.W))
  private val linearMask = Reg(UInt((p.varyings * 4).W))
  private val data = SyncReadMem(quads, new RasterQuad(g))
  private val retained = Reg(new RasterQuad(g))
  private val owner = Reg(UInt(cuWidth.W))
  private val request = Reg(new FragmentInterpolationWarpRequest(config))
  private val remaining = Reg(UInt(config.lanes.W))
  private val result = Reg(new FragmentInterpolationWarpReply(config))
  private val cancelled = RegInit(false.B)
  private val stopping = io.cancel || cancelled

  io.invocations := stored << 2
  when(io.clear) {
    assert(!io.busy && !io.executing && !io.capture.valid, "fragment interpolation batch cleared while owned")
    stored := 0.U
  }
  when(io.capture.valid) {
    assert(!io.busy && !io.executing && stored < quads.U, "fragment interpolation storage exceeded its launch")
    when(stored === 0.U) {
      primitive := io.capture.bits.primitive
      samples := io.capture.bits.sampleMode
      linearMask := io.capture.bits.linearMask
    }.otherwise {
      assert(samples === io.capture.bits.sampleMode, "fragment interpolation sample mode changed within a launch")
      assert(linearMask === io.capture.bits.linearMask, "fragment interpolation qualifiers changed within a launch")
    }
    data.write(stored(addressWidth - 1, 0), io.capture.bits.quad)
    stored := stored + 1.U
  }

  private val arbitration = Module(new RRArbiter(new FragmentInterpolationWarpRequest(config), computeUnits))
  for (cu <- 0 until computeUnits) {
    io.cu(cu).cancel := io.cancel
    arbitration.io.in(cu) <> io.cu(cu).request
    io.cu(cu).reply.valid := phase === Phase.reply && owner === cu.U
    io.cu(cu).reply.bits := result
    when(io.cu(cu).reply.fire) { phase := Phase.idle }
  }
  arbitration.io.out.ready := phase === Phase.idle && io.executing
  // A queued CU offer must also hold the launch until it has received its answer.
  io.busy := phase =/= Phase.idle || (io.executing && arbitration.io.out.valid)
  private val offered = arbitration.io.out.bits
  private val outOfBounds = (0 until config.lanes)
    .map(i => offered.mask(i) && (offered.localInvocationBase +& i.U) >= io.invocations)
    .reduce(_ || _)
  when(arbitration.io.out.fire) {
    owner := arbitration.io.chosen
    request := offered
    result.warp := offered.warp
    result.values.foreach(_ := 0.U)
    result.retired := 0.U
    result.status := FragmentInterpolationQueryStatus.ok.U
    remaining := offered.mask
    cancelled := false.B
    phase := Phase.read
    when(io.cancel) {
      result.status := FragmentInterpolationQueryStatus.cancelled.U
      phase := Phase.reply
    }.elsewhen(outOfBounds || !offered.mask.orR || offered.warp >= config.warps.U) {
      result.status := FragmentInterpolationQueryStatus.invalid.U
      phase := Phase.reply
    }
  }

  when(io.cancel && phase =/= Phase.idle && phase =/= Phase.reply) { cancelled := true.B }
  private val lane = PriorityEncoder(remaining)
  private val localIndex = request.localInvocationBase + lane
  private val slot = (localIndex >> 2)(addressWidth - 1, 0)
  private val read = data.read(slot, phase === Phase.read && !stopping)
  private val evaluator = Module(new FragmentInterpolationQueryUnit(p, g, tagWidth = log2Ceil(config.lanes)))
  evaluator.io.cancel := stopping
  evaluator.io.bind.valid := phase === Phase.bind && !stopping
  evaluator.io.bind.bits.primitive := primitive
  evaluator.io.bind.bits.quad := retained
  evaluator.io.bind.bits.sampleMode := samples
  evaluator.io.bind.bits.linearMask := linearMask
  evaluator.io.query.valid := phase === Phase.query && !stopping
  evaluator.io.query.bits.tag := lane
  evaluator.io.query.bits.lane := localIndex(1, 0)
  evaluator.io.query.bits.component := request.components(lane)
  evaluator.io.query.bits.mode := request.mode
  evaluator.io.query.bits.sampleIndex := request.x(lane).asSInt
  evaluator.io.query.bits.offset(0) := request.x(lane)
  evaluator.io.query.bits.offset(1) := request.y(lane)
  evaluator.io.reply.ready := phase === Phase.evaluate
  evaluator.io.release.valid := phase === Phase.release && !stopping
  evaluator.io.release.bits := true.B

  private def finishCancelled(): Unit = {
    result.status := FragmentInterpolationQueryStatus.cancelled.U
    phase := Phase.reply
  }
  switch(phase) {
    is(Phase.read) {
      when(stopping) { finishCancelled() }.otherwise { phase := Phase.retain }
    }
    is(Phase.retain) {
      when(stopping) { finishCancelled() }.otherwise { retained := read; phase := Phase.bind }
    }
    is(Phase.bind) {
      when(stopping) { finishCancelled() }.elsewhen(evaluator.io.bind.fire) { phase := Phase.query }
    }
    is(Phase.query) {
      when(stopping) { finishCancelled() }.elsewhen(evaluator.io.query.fire) { phase := Phase.evaluate }
    }
    is(Phase.evaluate) {
      when(evaluator.io.reply.fire) {
        assert(evaluator.io.reply.bits.tag === lane, "interpolation lane changed before its result")
        result.values(lane) := evaluator.io.reply.bits.value
        result.status := evaluator.io.reply.bits.status
        phase := Phase.release
      }
    }
    is(Phase.release) {
      when(stopping) { finishCancelled() }.elsewhen(evaluator.io.release.fire) {
        val next = remaining & ~UIntToOH(lane, config.lanes)
        remaining := next
        when(result.status =/= FragmentInterpolationQueryStatus.ok.U) { phase := Phase.reply }
          .elsewhen(next.orR) { phase := Phase.read }
          .otherwise { result.retired := request.mask; phase := Phase.reply }
      }
    }
  }
}
