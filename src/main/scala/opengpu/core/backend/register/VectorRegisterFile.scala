package opengpu.core.backend.register

import chisel3._
import chisel3.util._
import opengpu.config.GpuConfig

class VectorRegisterRead(config: GpuConfig) extends Bundle {
  val warpId = UInt(config.warpIdWidth.W)
  val vs1 = UInt(5.W)
  val vs2 = UInt(5.W)
  // Odd half of the narrowing source pair; driven as vs2 + 1 by issue.
  val vs2Odd = UInt(5.W)
  val vd = UInt(5.W)
}

class VectorRegisterWrite(config: GpuConfig) extends Bundle {
  val warpId = UInt(config.warpIdWidth.W)
  val vd = UInt(5.W)
  val data = Vec(config.lanes, UInt(config.xLen.W))
}

class VectorRegisterBankWrite(config: GpuConfig) extends Bundle {
  val vd = UInt(5.W)
  val data = Vec(config.lanes, UInt(config.xLen.W))
}

/** Reference storage for one warp. The issue pipeline uses synchronous reads with write priority. Standalone users can
  * instead request combinational reads with forwarding.
  */
private class VectorRegisterBank(config: GpuConfig, synchronousReads: Boolean) extends Module {
  private val vectorWidth = config.lanes * config.xLen
  val io = IO(new Bundle {
    val vs1 = Input(UInt(5.W))
    val vs2 = Input(UInt(5.W))
    val vs2Odd = Input(UInt(5.W))
    val vd = Input(UInt(5.W))
    val vs1Data = Output(Vec(config.lanes, UInt(config.xLen.W)))
    val vs2Data = Output(Vec(config.lanes, UInt(config.xLen.W)))
    val vs2OddData = Output(Vec(config.lanes, UInt(config.xLen.W)))
    val oldVdData = Output(Vec(config.lanes, UInt(config.xLen.W)))
    val predicateMask = Output(UInt(config.lanes.W))
    val write = Flipped(Valid(new VectorRegisterBankWrite(config)))
  })

  private def writeThrough(address: UInt, macroRead: UInt): UInt = {
    val conflict = io.write.valid && io.write.bits.vd === address
    Mux(conflict, io.write.bits.data.asUInt, macroRead)
  }

  if (synchronousReads) {
    val storage = SyncReadMem(32, UInt(vectorWidth.W))
    when(io.write.valid) {
      storage.write(io.write.bits.vd, io.write.bits.data.asUInt)
    }
    def readPort(address: UInt): Vec[UInt] =
      storage
        .read(address, !io.write.valid)
        .asTypeOf(Vec(config.lanes, UInt(config.xLen.W)))

    io.vs1Data := readPort(io.vs1)
    io.vs2Data := readPort(io.vs2)
    io.vs2OddData := readPort(io.vs2Odd)
    io.oldVdData := readPort(io.vd)
    io.predicateMask := readPort(0.U).asUInt(config.lanes - 1, 0)
  } else {
    val storage = Mem(32, UInt(vectorWidth.W))
    when(io.write.valid) {
      storage(io.write.bits.vd) := io.write.bits.data.asUInt
    }

    def readPort(address: UInt): Vec[UInt] = {
      val stored = storage(address)
      writeThrough(address, stored)
        .asTypeOf(Vec(config.lanes, UInt(config.xLen.W)))
    }

    io.vs1Data := readPort(io.vs1)
    io.vs2Data := readPort(io.vs2)
    io.vs2OddData := readPort(io.vs2Odd)
    io.oldVdData := readPort(io.vd)
    io.predicateMask := readPort(0.U).asUInt(config.lanes - 1, 0)
  }
}

/** Per-warp vector RF. Unlike the scalar RF, v0 is ordinary writable state. */
class VectorRegisterFile(
    config: GpuConfig = GpuConfig(),
    useBlackBox: Boolean = false,
    synchronousReads: Boolean = false
) extends Module {
  val io = IO(new Bundle {
    val read = Input(new VectorRegisterRead(config))
    val readEnable = Option.when(useBlackBox && synchronousReads)(Input(Bool()))
    val vs1Data = Output(Vec(config.lanes, UInt(config.xLen.W)))
    val vs2Data = Output(Vec(config.lanes, UInt(config.xLen.W)))
    val vs2OddData = Output(Vec(config.lanes, UInt(config.xLen.W)))
    val oldVdData = Output(Vec(config.lanes, UInt(config.xLen.W)))
    val predicateMask = Output(UInt(config.lanes.W))
    val write = Flipped(Valid(new VectorRegisterWrite(config)))
  })

  private val writeWarpValid = io.write.bits.warpId < config.warps.U
  private val zeroVector = 0.U.asTypeOf(Vec(config.lanes, UInt(config.xLen.W)))

  if (useBlackBox) {
    val write = io.write.valid && writeWarpValid
    val valid = io.read.warpId < config.warps.U
    val requested = io.readEnable.getOrElse(true.B)
    val read = requested && valid && !(write && io.read.warpId === io.write.bits.warpId)
    val responseValid = RegEnable(valid, requested)
    val addressWidth = log2Ceil(config.warps * 32)
    def address(warp: UInt, register: UInt): UInt = Cat(warp, register)(addressWidth - 1, 0)

    def readPort(register: UInt): Vec[UInt] = {
      val port = Module(new VectorOperandStore(config))
      port.io.read := read
      port.io.readAddress := address(io.read.warpId, register)
      port.io.write := write
      port.io.writeAddress := address(io.write.bits.warpId, io.write.bits.vd)
      port.io.writeData := io.write.bits.data.asUInt
      Mux(responseValid, port.io.readData.asTypeOf(zeroVector), zeroVector)
    }

    io.vs1Data := readPort(io.read.vs1)
    io.vs2Data := readPort(io.read.vs2)
    io.vs2OddData := readPort(io.read.vs2Odd)
    io.oldVdData := readPort(io.read.vd)

    // v0 is writable. Only the low lane-count bits are needed by the predicate port.
    val masks = Reg(Vec(config.warps, UInt(config.lanes.W)))
    def mask(warp: UInt): UInt = if (config.warps == 1) masks(0) else masks(warp)
    when(write && io.write.bits.vd === 0.U) {
      mask(io.write.bits.warpId) := io.write.bits.data.asUInt(config.lanes - 1, 0)
    }
    io.predicateMask := Mux(responseValid, RegEnable(mask(io.read.warpId), read), 0.U)
  } else {
    val responseWarpId = if (synchronousReads) RegNext(io.read.warpId) else io.read.warpId
    val readWarpValid = responseWarpId < config.warps.U
    val banks = Seq.tabulate(config.warps) { warp =>
      val bank = Module(new VectorRegisterBank(config, synchronousReads))
      bank.io.vs1 := io.read.vs1
      bank.io.vs2 := io.read.vs2
      bank.io.vs2Odd := io.read.vs2Odd
      bank.io.vd := io.read.vd
      bank.io.write.valid :=
        io.write.valid && writeWarpValid && io.write.bits.warpId === warp.U
      bank.io.write.bits.vd := io.write.bits.vd
      bank.io.write.bits.data := io.write.bits.data
      bank
    }

    def select(values: Seq[Vec[UInt]]): Vec[UInt] = {
      val byWarp = VecInit(values)
      val selected =
        if (config.warps == 1) byWarp(0) else byWarp(responseWarpId)
      Mux(readWarpValid, selected.asUInt, zeroVector.asUInt)
        .asTypeOf(Vec(config.lanes, UInt(config.xLen.W)))
    }

    io.vs1Data := select(banks.map(_.io.vs1Data))
    io.vs2Data := select(banks.map(_.io.vs2Data))
    io.vs2OddData := select(banks.map(_.io.vs2OddData))
    io.oldVdData := select(banks.map(_.io.oldVdData))
    val masksByWarp = VecInit(banks.map(_.io.predicateMask))
    val selectedMask =
      if (config.warps == 1) masksByWarp(0) else masksByWarp(responseWarpId)
    io.predicateMask := Mux(readWarpValid, selectedMask, 0.U)
  }
}
