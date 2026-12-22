package opengpu.graphics

import chisel3._
import chisel3.util._

/** Bounded debug-message record. `length` counts the leading payload bytes in little-endian order, up to 31.
  * Source/type/severity retain the API enum values; the log does not interpret them.
  */
class DebugMessage extends Bundle {
  val id = UInt(32.W); val source = UInt(4.W); val kind = UInt(4.W); val severity = UInt(3.W)
  val length = UInt(5.W); val words = Vec(8, UInt(32.W))
}

/** Ordered fixed-depth debug-message log with drop-on-full overflow.
  *
  * Insertion is always accepted. While the log is full the incoming record is dropped and the sticky overflow flag is
  * set; it clears once the log is empty. Reads return records in insertion order. An explicit reset clears the log, the
  * overflow flag and both pointers. The timestamp and current group key are sampled on insertion. Changing the filters
  * or group does not affect queued messages.
  */
class DebugMessageLog(depth: Int = 8) extends Module {
  require(depth >= 1 && (depth & (depth - 1)) == 0, "debug log depth must be a power of two")
  private val pointerWidth = log2Ceil(depth)
  private val countWidth = log2Ceil(depth + 1)
  val io = IO(new Bundle {
    val in = Flipped(Decoupled(new DebugMessage)); val out = Decoupled(new DebugMessage)
    val timestamp = Input(UInt(64.W)); val labels = new DebugLabelPort
    val outTimestamp = Output(UInt(64.W)); val outLabel = Output(new DebugLabelKey); val outLabelValid = Output(Bool())
    val idFilterEnable = Input(Bool()); val ids = Input(Vec(16, UInt(32.W))); val idValid = Input(UInt(16.W))
    val reset = Input(Bool()); val count = Output(UInt(countWidth.W))
    val overflow = Output(Bool()); val full = Output(Bool())

    /** Compound filter: a message is retained only when its severity, source and type each have an enabled bit.
      * Filtered messages are dropped silently and do not set overflow.
      */
    val filterEnable = Input(Bool()); val severityMask = Input(UInt(8.W))
    val sourceMask = Input(UInt(16.W)); val typeMask = Input(UInt(16.W))
  })
  private val store = Module(new DebugLabelStore)
  store.io.write <> io.labels.write
  store.io.remove <> io.labels.remove
  store.io.query <> io.labels.query
  store.io.result <> io.labels.result
  store.io.push <> io.labels.push
  store.io.pop <> io.labels.pop
  store.io.count <> io.labels.count
  store.io.full <> io.labels.full
  store.io.overflow <> io.labels.overflow
  store.io.groupDepth <> io.labels.groupDepth
  store.io.group <> io.labels.group
  store.io.groupValid <> io.labels.groupValid
  store.io.clear := io.reset
  private val filter = Module(new DebugMessageIdFilterUnit(16))
  filter.io.in <> io.in
  filter.io.enable := io.idFilterEnable
  filter.io.ids := io.ids
  filter.io.valid := io.idValid
  private val envelope = Module(new DebugMessageEnvelopeUnit)
  envelope.io.in <> filter.io.out
  envelope.io.timestamp := io.timestamp
  envelope.io.label := store.io.group.key
  envelope.io.labelValid := store.io.groupValid
  private val record = envelope.io.out
  record.ready := true.B
  private val memory = Reg(Vec(depth, new DebugMessageEnvelope))
  private val head = RegInit(0.U(pointerWidth.W)); private val tail = RegInit(0.U(pointerWidth.W))
  private val count = RegInit(0.U(countWidth.W)); private val overflow = RegInit(false.B)
  private val full = count === depth.U
  io.out.valid := count =/= 0.U && !io.reset
  private val oldest = memory(head)
  io.out.bits := oldest.message
  io.outTimestamp := oldest.timestamp
  io.outLabel := oldest.label
  io.outLabelValid := oldest.labelValid
  io.count := count; io.full := full; io.overflow := overflow
  when(io.reset) {
    head := 0.U; tail := 0.U; count := 0.U; overflow := false.B
  }.otherwise {
    val accepted = io.severityMask(io.in.bits.severity) && io.sourceMask(io.in.bits.source) &&
      io.typeMask(io.in.bits.kind)
    val filtered = io.filterEnable && !accepted
    val enqueue = record.fire && !filtered && !full
    when(record.fire && !filtered && full) { overflow := true.B }
      .elsewhen(enqueue) { memory(tail) := record.bits; tail := tail + 1.U }
    when(io.out.fire) { head := head + 1.U }
    count := (count + enqueue.asUInt - io.out.fire.asUInt)(countWidth - 1, 0)
    when(io.out.fire && count === 1.U && !enqueue) { overflow := false.B }
  }
}
