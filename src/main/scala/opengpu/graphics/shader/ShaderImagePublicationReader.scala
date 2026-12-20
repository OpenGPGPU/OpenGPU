package opengpu.graphics

import chisel3._
import chisel3.util._
import opengpu.config.{CachePolicy, GpuConfig}
import opengpu.core.memory.{ComputeMemoryRequest, ComputeMemoryResponse}

import opengpu.system.FragmentBufferTasks

/** Zero disables the publication. GIR2 requires an explicitly configured fragment buffer owner. */
class ShaderImagePublication extends Bundle {
  val version = UInt(2.W)
  val address = UInt(32.W)
}
object ShaderImagePublication {
  def legal(p: ShaderImagePublication): Bool = legal(p, false)
  def legal(p: ShaderImagePublication, fragmentBuffersAvailable: Boolean): Bool =
    (p.version === 0.U && p.address === 0.U) ||
      ((p.version === 1.U || (fragmentBuffersAvailable.B && p.version === 2.U)) && p.address(5, 0) === 0.U && p.address
        .pad(33) + 64.U <= (BigInt(1) << 32).U)
}
class FragmentBufferPublication extends Bundle {
  val storageVersion = UInt(2.W)
  val storageBase = UInt(32.W)
  val counterVersion = UInt(2.W)
  val counterBase = UInt(32.W)

  def storageLimit: UInt = storageBase +& ShaderImagePublicationLayout.storageBytes.U
  def counterLimit: UInt = counterBase +& ShaderImagePublicationLayout.counterBytes.U
}
class ShaderImagePublicationRoot(fragmentBuffersAvailable: Boolean) extends Bundle {
  def this() = this(false)
  val buffers = Option.when(fragmentBuffersAvailable)(new FragmentBufferPublication)
  val identity = new GraphicsWorkIdentity
  val stage = UInt(GraphicsStage.width.W)
  val tableVersion = UInt(8.W)
  val tableBase = UInt(32.W)
  val tableLimit = UInt(33.W)
}
object ShaderImagePublicationLayout {
  val magic = BigInt("47495201", 16); val words = 16; val bytes = 64
  val bufferMagic = BigInt("47495202", 16)
  val storageBytes = 4 * 64
  val counterBytes = 64
  def fields(root: ShaderImagePublicationRoot): Seq[NativeTypedGraphicsLayout.Field] = {
    import NativeTypedGraphicsLayout.Field
    Seq(
      Field("identity.context", 3, root.identity.context),
      Field("identity.pass", 4, root.identity.pass),
      Field("identity.generation", 5, root.identity.generation),
      Field("stage", 6, root.stage),
      Field("table.version", 7, root.tableVersion),
      Field("table.base", 8, root.tableBase),
      Field("table.limit", 9, root.tableLimit)
    ) ++ root.buffers.toSeq.flatMap { buffers =>
      Seq(
        Field("storage.version", 11, buffers.storageVersion),
        Field("storage.base", 12, buffers.storageBase),
        Field("counter.version", 13, buffers.counterVersion),
        Field("counter.base", 14, buffers.counterBase)
      )
    }
  }
}
class ShaderImagePublicationRequest extends Bundle {
  val publication = new ShaderImagePublication
  val identity = new GraphicsWorkIdentity
}
class ShaderImagePublicationResult(fragmentBuffersAvailable: Boolean) extends Bundle {
  def this() = this(false)
  val fragmentBuffers = Option.when(fragmentBuffersAvailable)(new FragmentBufferTasks)

  /** 0 success, 1 malformed descriptor, 2 bounds, 3 memory fault, 4 cancelled, 5 identity/stage. */
  val status = UInt(3.W)
  val task = new ShaderImageTask
}

/** Reads one immutable fragment image root. The enclosing owner must pin the root, table, backing allocations and VM
  * until all tasks using it drain; this module does not prove physical alias separation or API visibility.
  */
class ShaderImagePublicationReader(config: GpuConfig = GpuConfig(), fragmentBuffersAvailable: Boolean = false)
    extends Module {
  def this(config: GpuConfig) = this(config, false)
  require(config.xLen == 32)
  val io = IO(new Bundle {
    val in = Flipped(Decoupled(new ShaderImagePublicationRequest))
    val out = Decoupled(new ShaderImagePublicationResult(fragmentBuffersAvailable))
    val memoryRequest = Decoupled(new ComputeMemoryRequest(config, 64, 1))
    val memoryResponse = Flipped(Decoupled(new ComputeMemoryResponse(64, 1)))
    val cancel = Input(Bool())
    val busy = Output(Bool())
  })
  private object State extends ChiselEnum { val idle, check, offer, waitReply, verify, finish, complete = Value }
  private val phase = RegInit(State.idle)
  private val request = Reg(new ShaderImagePublicationRequest)
  private val root = Reg(new ShaderImagePublicationRoot(fragmentBuffersAvailable))
  private val result = Reg(new ShaderImagePublicationResult(fragmentBuffersAvailable))
  private val status = RegInit(0.U(3.W))
  private val malformed = RegInit(false.B)
  private val active = phase =/= State.idle && phase =/= State.complete
  private val stop = status =/= 0.U || io.cancel
  io.in.ready := phase === State.idle && !io.cancel
  io.out.valid := phase === State.complete; io.out.bits := result
  io.busy := phase =/= State.idle
  io.memoryRequest.valid := phase === State.offer
  io.memoryRequest.bits := 0.U.asTypeOf(io.memoryRequest.bits)
  io.memoryRequest.bits.address := request.publication.address
  io.memoryRequest.bits.sizeLog2 := 6.U; io.memoryRequest.bits.byteMask := Fill(64, 1.U(1.W))
  io.memoryRequest.bits.cachePolicy := CachePolicy.uncached
  io.memoryResponse.ready := phase === State.waitReply && io.memoryResponse.bits.transactionId === 0.U
  private val fields = ShaderImagePublicationLayout.fields(root)
  NativeTypedGraphicsLayout.check(root, fields, ShaderImagePublicationLayout.words)
  private val bad = NativeTypedGraphicsLayout.receive(
    fields,
    ShaderImagePublicationLayout.words,
    ShaderImagePublicationLayout.magic,
    0.U,
    io.memoryResponse.bits.readData,
    io.memoryResponse.fire && !io.memoryResponse.bits.fault && !stop,
    alternateRecord = Option.when(fragmentBuffersAvailable)((ShaderImagePublicationLayout.bufferMagic, 2))
  )
  private val wrongVersion = io.memoryResponse.bits.readData(95, 64) =/= request.publication.version
  when(active && io.cancel && status === 0.U) { status := 4.U }
  switch(phase) {
    is(State.idle) {
      when(io.in.fire) {
        request := io.in.bits; root := 0.U.asTypeOf(root); status := 0.U; malformed := false.B; phase := State.check
      }
    }
    is(State.check) {
      when(stop) { phase := State.finish }
        .elsewhen(!ShaderImagePublication.legal(request.publication, fragmentBuffersAvailable)) {
          status := 1.U; phase := State.finish
        }
        .elsewhen(request.publication.version === 0.U) { phase := State.finish }
        .otherwise { phase := State.offer }
    }
    // Once offered, a request remains valid even if cancellation arrives.
    is(State.offer) { when(io.memoryRequest.fire) { phase := State.waitReply } }
    is(State.waitReply) {
      when(io.memoryResponse.fire) {
        when(io.memoryResponse.bits.fault && !stop) { status := 3.U }
        when(!io.memoryResponse.bits.fault && !stop) { malformed := bad || wrongVersion }
        phase := State.verify
      }
    }
    is(State.verify) {
      val limit = root.tableLimit; val base = root.tableBase
      val bounds = base(5, 0) === 0.U && limit(5, 0) === 0.U && limit > base &&
        limit <= (BigInt(1) << 32).U && (limit - base)(7, 0) === 0.U
      val extended = request.publication.version === 2.U
      val imageAbsent = extended && root.tableVersion === 0.U && base === 0.U && limit === 0.U
      val invalidTables = root.buffers
        .map { b =>
          def invalid(version: UInt, address: UInt): Bool = version === 3.U || (!version.orR && address.orR)
          Mux(
            extended,
            (!b.storageVersion.orR && !b.counterVersion.orR) ||
              invalid(b.storageVersion, b.storageBase) || invalid(b.counterVersion, b.counterBase),
            b.asUInt.orR
          )
        }
        .getOrElse(false.B)
      val invalidRanges = root.buffers
        .map { b =>
          val address = request.publication.address
          def invalid(start: UInt, end: UInt): Bool =
            start(5, 0).orR || end > (BigInt(1) << 32).U ||
              (start < address +& 64.U && end > address) ||
              (root.tableVersion.orR && start < limit && end > base)
          val storage = b.storageVersion.orR
          val counter = b.counterVersion.orR
          extended && ((storage && invalid(b.storageBase, b.storageLimit)) ||
            (counter && invalid(b.counterBase, b.counterLimit)) ||
            (storage && counter && b.storageBase < b.counterLimit && b.storageLimit > b.counterBase) ||
            (root.tableVersion.orR && base < address +& 64.U && limit > address))
        }
        .getOrElse(false.B)
      when(!stop) {
        when(malformed || invalidTables || (!imageAbsent && root.tableVersion =/= 1.U)) { status := 1.U }
          .elsewhen(root.identity.asUInt =/= request.identity.asUInt || root.stage =/= GraphicsStage.fragment.U) {
            status := 5.U
          }
          .elsewhen(invalidRanges || (!imageAbsent && !bounds)) { status := 2.U }
      }
      phase := State.finish
    }
    is(State.finish) {
      result := 0.U.asTypeOf(result); result.status := Mux(io.cancel && status === 0.U, 4.U, status)
      result.task.stage := GraphicsStage.fragment.U
      when(!stop && request.publication.version.orR && root.tableVersion === 1.U) {
        result.task.enabled := true.B; result.task.table.version := root.tableVersion
        result.task.table.identity := root.identity; result.task.table.base := root.tableBase;
        result.task.table.limit := root.tableLimit
      }
      result.fragmentBuffers.foreach { tasks =>
        val b = root.buffers.get
        when(!stop && request.publication.version === 2.U) {
          when(b.storageVersion.orR) {
            tasks.storage.enabled := true.B
            tasks.storage.table.version := b.storageVersion
            tasks.storage.table.identity := root.identity
            tasks.storage.table.base := b.storageBase
            tasks.storage.table.limit := b.storageLimit
          }
          when(b.counterVersion.orR) {
            tasks.counter.enabled := true.B
            tasks.counter.table.version := b.counterVersion
            tasks.counter.table.identity := root.identity
            tasks.counter.table.base := b.counterBase
            tasks.counter.table.limit := b.counterLimit
          }
        }
      }
      phase := State.complete
    }
    is(State.complete) { when(io.out.fire) { phase := State.idle } }
  }
}
