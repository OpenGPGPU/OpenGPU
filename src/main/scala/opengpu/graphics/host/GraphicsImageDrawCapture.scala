package opengpu.graphics

import chisel3._
import opengpu.core.memory.StorageDescriptorTable
import opengpu.system.FragmentBufferTasks

/** Snapshots a validated publication at the same boundary as its draw. */
class GraphicsImageDrawCapture(fragmentBuffersAvailable: Boolean) extends Module {
  def this() = this(false)
  val io = IO(new Bundle {
    val capture = Input(Bool())
    val task = Input(new ShaderImageTask)
    val identity = Input(new GraphicsWorkIdentity)
    val sideEffectFree = Input(Bool())
    val captured = Output(new ShaderImageTask)
    val fragmentBuffers = Option.when(fragmentBuffersAvailable)(Input(new FragmentBufferTasks))
    val capturedBuffers = Option.when(fragmentBuffersAvailable)(Output(new FragmentBufferTasks))
    val invalid = Output(Bool())
  })
  private val task = RegInit(0.U.asTypeOf(new ShaderImageTask))
  private val identity = RegInit(0.U.asTypeOf(new GraphicsWorkIdentity))
  private val sideEffectFree = RegInit(false.B)
  when(io.capture) {
    task := io.task
    identity := io.identity
    sideEffectFree := io.sideEffectFree
  }
  io.captured := task
  private val invalidBuffers = io.fragmentBuffers
    .map { input =>
      val buffers = RegInit(0.U.asTypeOf(new FragmentBufferTasks))
      when(io.capture) { buffers := input }
      io.capturedBuffers.get := buffers
      def invalid(table: StorageDescriptorTable): Bool =
        sideEffectFree || table.identity.asUInt =/= identity.asUInt || !table.supported ||
          table.base(5, 0).orR || table.limit(5, 0).orR || table.limit <= table.base ||
          table.limit > (BigInt(1) << 32).U
      (buffers.storage.enabled && invalid(buffers.storage.table)) ||
      (buffers.counter.enabled && invalid(buffers.counter.table))
    }
    .getOrElse(false.B)
  io.invalid := invalidBuffers || (task.enabled && (task.table.identity.asUInt =/= identity.asUInt || sideEffectFree))
}
