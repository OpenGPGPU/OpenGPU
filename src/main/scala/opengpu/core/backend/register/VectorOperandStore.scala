package opengpu.core.backend.register

import chisel3._
import chisel3.util._
import opengpu.config.GpuConfig
import opengpu.core.memory.L2SramArray

/** One synchronous operand copy. Each 256-row page packs eight warps.
  *
  * Every row has a slot in each of two 1RW banks. The read uses the slot of the last write and a concurrent write uses
  * the opposite bank. Each operand has its own selectors because the four reads can choose different banks. The
  * register manager prevents simultaneous reads and writes of the same warp.
  */
private[register] class VectorOperandStore(config: GpuConfig) extends Module {
  private val rows = 32 * config.warps
  private val width = config.xLen * config.lanes
  private val pages = (rows + 255) / 256
  private val addressWidth = log2Ceil(rows)
  val io = IO(new Bundle {
    val read = Input(Bool())
    val readAddress = Input(UInt(addressWidth.W))
    val write = Input(Bool())
    val writeAddress = Input(UInt(addressWidth.W))
    val writeData = Input(UInt(width.W))
    val readData = Output(UInt(width.W))
  })

  private def page(address: UInt): UInt = if (pages == 1) 0.U else address(addressWidth - 1, 8)
  private def bank(read: Bool, write: Bool): UInt = {
    val data = Seq.tabulate(pages) { index =>
      val slices = (0 until width by 512).map { offset =>
        val bits = math.min(width - offset, 512)
        val memory = Module(new L2SramArray(256, bits, useBlackBox = true))
        memory.io.readEnable := read && page(io.readAddress) === index.U
        memory.io.writeEnable := write && page(io.writeAddress) === index.U
        memory.io.readAddress := io.readAddress.pad(8)(7, 0)
        memory.io.writeAddress := io.writeAddress.pad(8)(7, 0)
        memory.io.writeData := io.writeData(offset + bits - 1, offset)
        memory.io.readData
      }
      Cat(slices.reverse)
    }
    if (pages == 1) data.head else VecInit(data)(RegEnable(page(io.readAddress), io.read))
  }

  if (config.warps == 1) {
    io.readData := bank(io.read, io.write)
  } else {
    // As with the data and v0 mask, reset must retain these bits. Either power-up value is legal for an
    // unwritten row. The first write assigns its slot without consulting the previous slot of the destination.
    val latest = Reg(Vec(rows, Bool()))
    val readB = io.read && latest(io.readAddress)
    when(io.write) {
      latest(io.writeAddress) := !readB
    }
    val a = bank(io.read && !readB, io.write && readB)
    val b = bank(readB, io.write && !readB)
    io.readData := Mux(RegEnable(readB, io.read), b, a)
  }
}
