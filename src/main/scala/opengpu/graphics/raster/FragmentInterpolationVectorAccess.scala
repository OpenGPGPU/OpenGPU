package opengpu.graphics

import chisel3._
import chisel3.util._
import opengpu.config.GpuConfig
import opengpu.core.backend.{VectorCommitRequest, VectorTextureRequest}
import opengpu.dispatch.KernelLaunch

/** vinterp vd, components, location. The offset form uses an even vector pair for X and Y. */
object FragmentInterpolationOpcode {
  val function = 34
  def mode(instruction: UInt): UInt = instruction(13, 12)
  def legal(instruction: UInt): Bool =
    instruction(6, 0) === "h2b".U && instruction(31, 26) === function.U && !instruction(14) &&
      (mode(instruction) =/= FragmentInterpolationLocationMode.offset.U || !instruction(20))
}

object FragmentInterpolationProgram {
  val version = 1
  def supports(offered: UInt, available: Boolean): Bool =
    !offered.orR || (available.B && offered === version.U)
  def legal(config: GpuConfig, offered: UInt, launch: KernelLaunch): Bool =
    offered === version.U && launch.gridSize.map(_ === 1.U).reduce(_ && _) &&
      launch.localSize(0) >= 4.U && launch.localSize(0) <= (config.lanes * config.warps).U &&
      launch.localSize(0)(1, 0) === 0.U && launch.localSize(1) === 1.U && launch.localSize(2) === 1.U
}

class FragmentInterpolationWarpLaunch(config: GpuConfig) extends Bundle {
  val warp = UInt(config.warpIdWidth.W)
  val localInvocationBase = UInt(32.W)
  val mask = UInt(config.lanes.W)
}

/** One issued interpolation instruction per CU. The dispatch-owned bases survive physical warp-slot reuse. */
class FragmentInterpolationVectorAccess(config: GpuConfig) extends Module {
  require(config.xLen == 32 && config.lanes >= 4 && config.lanes % 4 == 0 && config.lanes * config.warps <= 255)
  val io = IO(new Bundle {
    val start = Input(Bool())
    val end = Input(Bool())
    val warpStart = Flipped(Valid(new FragmentInterpolationWarpLaunch(config)))
    val warpEnd = Flipped(Valid(UInt(config.warpIdWidth.W)))
    val enabled = Output(Bool())
    val cancel = Input(Bool())
    val busy = Output(Bool())
    val in = Flipped(Decoupled(new VectorTextureRequest(config)))
    val request = Decoupled(new FragmentInterpolationWarpRequest(config))
    val reply = Flipped(Decoupled(new FragmentInterpolationWarpReply(config)))
    val commit = Decoupled(new VectorCommitRequest(config))
    val status = Output(UInt(2.W))
  })

  private object Phase extends ChiselEnum { val idle, check, offer, waitReply, commit = Value }
  private val phase = RegInit(Phase.idle)
  private val enabled = RegInit(false.B)
  private val warps = RegInit(0.U(config.warps.W))
  private val bases = Reg(Vec(config.warps, UInt(32.W)))
  private val masks = Reg(Vec(config.warps, UInt(config.lanes.W)))
  private val issued = Reg(new VectorTextureRequest(config))
  private val request = Reg(new FragmentInterpolationWarpRequest(config))
  private val values = Reg(Vec(config.lanes, UInt(32.W)))
  private val status = RegInit(FragmentInterpolationQueryStatus.ok.U(2.W))
  private val cancelled = RegInit(false.B)
  private val stop = io.cancel || cancelled

  io.enabled := enabled
  io.busy := phase =/= Phase.idle
  io.status := status
  when(io.start) {
    assert(!enabled && !io.busy, "fragment interpolation launch reused an active binding")
    enabled := true.B
  }
  when(io.end) {
    assert(!io.busy && !warps.orR, "fragment interpolation launch ended before its warps drained")
    enabled := false.B
  }
  private val start = io.warpStart.valid && enabled
  private val end = io.warpEnd.valid && enabled
  private val started = UIntToOH(io.warpStart.bits.warp, config.warps)
  private val ended = UIntToOH(io.warpEnd.bits, config.warps)
  when(start) {
    assert(started.orR && !(warps & started).orR, "fragment interpolation warp slot reused while resident")
    if (config.warps == 1) {
      bases(0) := io.warpStart.bits.localInvocationBase; masks(0) := io.warpStart.bits.mask
    } else {
      bases(io.warpStart.bits.warp) := io.warpStart.bits.localInvocationBase
      masks(io.warpStart.bits.warp) := io.warpStart.bits.mask
    }
  }
  when(start || end) { warps := (warps & ~Mux(end, ended, 0.U)) | Mux(start, started, 0.U) }
  when(io.cancel && io.busy && phase =/= Phase.commit) { cancelled := true.B }

  private val warp = io.in.bits.issued.decode.warpId
  private val bits = io.in.bits.issued
  private val selectedMask = if (config.warps == 1) masks(0) else masks(warp)
  private val selectedBase = if (config.warps == 1) bases(0) else bases(warp)
  private val executionMask = io.in.bits.executionMask & bits.decode.activeMask
  private val resident = (warps & UIntToOH(warp, config.warps)).orR
  private val badComponent = (0 until config.lanes).map(i => executionMask(i) && bits.vs1Data(i) >= 64.U).reduce(_ || _)
  private val invalid = Reg(Bool())
  io.in.ready := enabled && phase === Phase.idle && !io.end
  when(io.in.fire) {
    issued := io.in.bits
    invalid := !resident || (executionMask & ~selectedMask).orR || badComponent ||
      !FragmentInterpolationOpcode.legal(bits.decode.instruction)
    request.warp := warp
    request.localInvocationBase := selectedBase
    request.mask := executionMask
    request.mode := FragmentInterpolationOpcode.mode(bits.decode.instruction)
    request.x := bits.vs2Data
    request.y := bits.vs2OddData
    for (i <- 0 until config.lanes) { request.components(i) := bits.vs1Data(i)(6, 0) }
    values := bits.oldVdData
    status := FragmentInterpolationQueryStatus.ok.U
    cancelled := io.cancel
    phase := Phase.check
  }

  private def finish(code: Int): Unit = {
    status := code.U
    phase := Phase.commit
  }
  when(phase === Phase.check) {
    when(stop) { finish(FragmentInterpolationQueryStatus.cancelled) }
      .elsewhen(invalid) { finish(FragmentInterpolationQueryStatus.invalid) }
      .elsewhen(!request.mask.orR) { finish(FragmentInterpolationQueryStatus.ok) }
      .otherwise { phase := Phase.offer }
  }
  io.request.valid := phase === Phase.offer
  io.request.bits := request
  when(io.request.fire) { phase := Phase.waitReply }
  io.reply.ready := phase === Phase.waitReply
  when(io.reply.fire) {
    when(stop) { finish(FragmentInterpolationQueryStatus.cancelled) }
      .elsewhen(io.reply.bits.warp =/= request.warp) { finish(FragmentInterpolationQueryStatus.invalid) }
      .elsewhen(io.reply.bits.status =/= FragmentInterpolationQueryStatus.ok.U) {
        status := io.reply.bits.status; phase := Phase.commit
      }
      .elsewhen(io.reply.bits.retired =/= request.mask) { finish(FragmentInterpolationQueryStatus.invalid) }
      .otherwise {
        for (i <- 0 until config.lanes) when(request.mask(i)) { values(i) := io.reply.bits.values(i) }
        phase := Phase.commit
      }
  }

  io.commit.valid := phase === Phase.commit
  io.commit.bits := 0.U.asTypeOf(io.commit.bits)
  io.commit.bits.writeback.warpId := issued.issued.decode.warpId
  io.commit.bits.writeback.vd := issued.issued.decode.instruction(11, 7)
  io.commit.bits.writeback.data := values
  io.commit.bits.writesVd := status === FragmentInterpolationQueryStatus.ok.U
  io.commit.bits.pc := issued.issued.decode.pc
  io.commit.bits.warpActiveMask := issued.issued.decode.activeMask
  when(io.commit.fire) { phase := Phase.idle }
}
