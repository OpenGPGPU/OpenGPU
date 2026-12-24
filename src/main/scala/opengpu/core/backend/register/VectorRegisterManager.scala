package opengpu.core.backend.register

import chisel3._
import chisel3.util._
import opengpu.config.GpuConfig
import opengpu.core.backend.scoreboard.{VectorRegisterReservation, VectorRegisterScoreboard}

class VectorIssueOperands(config: GpuConfig) extends Bundle {
  val request = new VectorRegisterReservation(config)
  val vs1Data = Vec(config.lanes, UInt(config.xLen.W))
  val vs2Data = Vec(config.lanes, UInt(config.xLen.W))
  val vs2OddData = Vec(config.lanes, UInt(config.xLen.W))
  val oldVdData = Vec(config.lanes, UInt(config.xLen.W))
  val predicateMask = UInt(config.lanes.W)
}

/** Elastic vector RF/scoreboard issue boundary with a synchronous SRAM response stage. */
class VectorRegisterManager(
    config: GpuConfig = GpuConfig(),
    useBlackBox: Boolean = false
) extends Module {
  val io = IO(new Bundle {
    val request = Flipped(Decoupled(new VectorRegisterReservation(config)))
    val issue = Decoupled(new VectorIssueOperands(config))
    val writeback = Flipped(Valid(new VectorRegisterWrite(config)))
    val cancel = Flipped(Valid(new opengpu.core.backend.scoreboard.VectorRegisterRelease(config)))
    val rawHazard = Output(Bool())
    val wawHazard = Output(Bool())
  })

  private val registerFile = Module(new VectorRegisterFile(config, useBlackBox, synchronousReads = true))
  private val scoreboard = Module(new VectorRegisterScoreboard(config))
  private val requestValid = RegInit(false.B)
  private val requestBits = Reg(new VectorRegisterReservation(config))
  private val issueValid = RegInit(false.B)
  private val issueBits = Reg(new VectorIssueOperands(config))
  private val canLoadIssue = !issueValid || io.issue.ready

  scoreboard.io.reserve.bits := requestBits
  scoreboard.io.release.valid := io.writeback.valid
  scoreboard.io.release.bits.warpId := io.writeback.bits.warpId
  scoreboard.io.release.bits.vd := io.writeback.bits.vd
  scoreboard.io.cancel := io.cancel

  registerFile.io.read.warpId := requestBits.warpId
  registerFile.io.read.vs1 := requestBits.vs1
  registerFile.io.read.vs2 := requestBits.vs2
  registerFile.io.read.vs2Odd := (requestBits.vs2 + 1.U)(4, 0)
  registerFile.io.read.vd := requestBits.vd
  registerFile.io.write := io.writeback

  io.issue.valid := issueValid
  io.issue.bits := issueBits

  val readValid = RegInit(false.B)
  val readBits = Reg(new VectorRegisterReservation(config))
  val moveRead = readValid && canLoadIssue
  val canLoadRead = !readValid || moveRead
  // Writeback takes priority in the same warp. Other warps can still launch a read.
  val writeConflict = io.writeback.valid &&
    io.writeback.bits.warpId === requestBits.warpId
  scoreboard.io.reserve.valid := requestValid && canLoadRead && !writeConflict
  val launchRead = scoreboard.io.reserve.fire
  registerFile.io.readEnable.foreach(_ := launchRead)
  io.request.ready := !requestValid || launchRead

  when(io.request.fire) {
    requestValid := true.B
    requestBits := io.request.bits
  }.elsewhen(launchRead) {
    requestValid := false.B
  }

  when(launchRead) {
    readValid := true.B
    readBits := requestBits
  }.elsewhen(moveRead) {
    readValid := false.B
  }

  // The SRAM output latches and bank selects hold until the next launch, even across writes.
  // Only the SyncReadMem reference needs a separate copy of a stalled response.
  private val response = Wire(new VectorIssueOperands(config))
  response.request := readBits
  response.vs1Data := registerFile.io.vs1Data
  response.vs2Data := registerFile.io.vs2Data
  response.vs2OddData := registerFile.io.vs2OddData
  response.oldVdData := registerFile.io.oldVdData
  response.predicateMask := registerFile.io.predicateMask
  private val operands =
    if (useBlackBox) response
    else {
      val stalled = readValid && !moveRead
      val saved = RegNext(stalled, false.B)
      Mux(saved, RegEnable(response, stalled && !saved), response)
    }
  when(canLoadIssue) {
    issueValid := readValid
    when(readValid) {
      issueBits := operands
    }
  }

  io.rawHazard := scoreboard.io.rawHazard
  io.wawHazard := scoreboard.io.wawHazard
}
