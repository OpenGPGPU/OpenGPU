package opengpu.core.memory

import chisel3._
import chisel3.experimental.hierarchy.{Instantiate, instantiable, public}
import chisel3.util._

/** A contiguous range of transaction IDs. Each instance owns distinct storage, including when the definition is reused.
  */
@instantiable
private[memory] class L2WaiterBlock(size: Int) extends Module {
  require(size > 0)
  private val indexWidth = math.max(1, log2Ceil(size))
  @public val io = IO(new Bundle {
    val lookup = Input(UInt(size.W))
    val insert = Input(Bool())
    val insertMask = Input(UInt(size.W))
    val remove = Input(Bool())
    val removeMask = Input(UInt(size.W))
    val contains = Output(Bool())
    val present = Output(Bool())
    val first = Output(UInt(indexWidth.W))
    val nextPresent = Output(Bool())
  })

  private val bits = RegInit(0.U(size.W))
  private val added = Mux(io.insert, io.insertMask, 0.U)
  private val removed = Mux(io.remove, io.removeMask, 0.U)
  // A retiring waiter clears its bit after any concurrent merge.
  private val next = (bits | added) & ~removed
  when(io.insert || io.remove) {
    bits := next
  }
  io.contains := (bits & io.lookup).orR
  io.present := bits.orR
  io.first := (if (size == 1) 0.U else L2PriorityEncoder(bits))
  io.nextPresent := next.orR
}

/** One MSHR entry. Split the bitmap at power-of-two boundaries so the final block can use its exact remaining width.
  */
@instantiable
private[memory] class L2WaiterSet(capacity: Int) extends Module {
  require(capacity > 0)
  private val idWidth = math.max(1, log2Ceil(capacity))
  @public val io = IO(new Bundle {
    val lookup = Input(UInt(idWidth.W))
    val allocate = Input(Bool())
    val allocationId = Input(UInt(idWidth.W))
    val retire = Input(Bool())
    val retirementId = Input(UInt(idWidth.W))
    val contains = Output(Bool())
    val first = Output(UInt(idWidth.W))
    val nextPresent = Output(Bool())
  })

  private val blockBits = 8
  private val blockSize = 1 << blockBits
  // Decode two more low bits than the block index needs. Each mask bit then drives at most 33 product blocks.
  private val decodeBits = blockBits + 2
  private val decodeSize = 1 << decodeBits
  private def mask(id: UInt): UInt =
    UIntToOH(id(math.min(idWidth, decodeBits) - 1, 0), math.min(capacity, decodeSize))
  private val lookupMask = mask(io.lookup)
  private val insertMask = mask(io.allocationId)
  private val removeMask = mask(io.retirementId)
  private val ranges = 0 until capacity by blockSize
  private val hits = Wire(Vec(ranges.size, Bool()))
  private val occupied = Wire(Vec(ranges.size, Bool()))
  private val candidates = ranges.map { base =>
    val index = base / blockSize
    val offset = base % decodeSize
    val size = math.min(capacity - base, blockSize)
    val block = Instantiate(new L2WaiterBlock(size)).io
    def selected(id: UInt): Bool = {
      val matches = if (idWidth <= blockBits) true.B else id(idWidth - 1, blockBits) === index.U
      if (size == blockSize) matches else matches && id < capacity.U
    }
    block.lookup := lookupMask(offset + size - 1, offset)
    block.insert := io.allocate && selected(io.allocationId)
    block.insertMask := insertMask(offset + size - 1, offset)
    block.remove := io.retire && selected(io.retirementId)
    block.removeMask := removeMask(offset + size - 1, offset)
    hits(index) := block.contains
    occupied(index) := block.nextPresent
    (block.present, base.U(idWidth.W) | block.first)
  }

  // Select the first nonempty range and its local ID in parallel at each level of the original encoder tree.
  private def first(waiters: IndexedSeq[(Bool, UInt)]): (Bool, UInt) = {
    if (waiters.size == 1) waiters.head
    else {
      val (low, high) = waiters.splitAt(1 << (log2Ceil(waiters.size) - 1))
      val (lowValid, lowId) = first(low)
      val (highValid, highId) = first(high)
      (lowValid || highValid, Mux(lowValid, lowId, highId))
    }
  }
  // The lookup mask already selects an exact bit across four adjacent blocks, including the short final range.
  // Only the upper ID bits need comparison after combining those hits.
  private val matched = hits.toSeq
    .grouped(decodeSize / blockSize)
    .zipWithIndex
    .map { case (group, index) =>
      val selected = if (idWidth <= decodeBits) true.B else io.lookup(idWidth - 1, decodeBits) === index.U
      selected && VecInit(group).asUInt.orR
    }
    .toSeq
  io.contains := VecInit(matched).asUInt.orR
  io.first := first(candidates)._2
  io.nextPresent := occupied.asUInt.orR
}
