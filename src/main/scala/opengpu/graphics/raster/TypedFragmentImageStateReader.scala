package opengpu.graphics

import chisel3._
import chisel3.util._
import opengpu.config.GpuConfig
import opengpu.system.FragmentBufferTasks
import opengpu.core.memory.{ComputeMemoryRequest, ComputeMemoryResponse}

class TypedFragmentImageStateRequest extends Bundle {
  val state = new TypedFragmentStateLookup
}
class TypedFragmentImageStateResult(f: FragmentShaderConfig, fragmentBuffersAvailable: Boolean) extends Bundle {
  def this(f: FragmentShaderConfig) = this(f, false)
  val fragmentBuffers = Option.when(fragmentBuffersAvailable)(new FragmentBufferTasks)
  val status = UInt(3.W)
  val stateValid = Bool()
  val state = new TypedFragmentState(f)
  val image = new ShaderImageTask
  val stateHit = Bool()
  val stateReadLines = UInt(4.W)
}

/** Atomically admit a fragment state and its immutable resource publication. The publication reference belongs to the
  * validated state record. State-cache hits still revalidate the image root. The caller owns physical alias checks and
  * pins both publications and their VM through all resulting draws.
  */
class TypedFragmentImageStateReader(
    config: GpuConfig = GpuConfig(),
    f: FragmentShaderConfig = FragmentShaderConfig(),
    g: GraphicsConfig = GraphicsConfig(),
    nativeAdvanced: Boolean = false,
    geometryInput: Boolean = false,
    sampleShading: Boolean = false,
    primitiveIdInput: Boolean = false,
    geometryMaskControl: Boolean = false,
    fragmentInterpolationAvailable: Boolean = false,
    rasterSampleMask: Boolean = false,
    rasterCenterCoverage: Boolean = false,
    orderedDither: Boolean = false,
    fragmentBuffersAvailable: Boolean = false
) extends Module {
  def this(
      config: GpuConfig,
      f: FragmentShaderConfig,
      g: GraphicsConfig,
      nativeAdvanced: Boolean,
      geometryInput: Boolean,
      sampleShading: Boolean,
      primitiveIdInput: Boolean,
      geometryMaskControl: Boolean,
      fragmentInterpolationAvailable: Boolean,
      rasterSampleMask: Boolean,
      rasterCenterCoverage: Boolean,
      orderedDither: Boolean
  ) = this(
    config,
    f,
    g,
    nativeAdvanced,
    geometryInput,
    sampleShading,
    primitiveIdInput,
    geometryMaskControl,
    fragmentInterpolationAvailable,
    rasterSampleMask,
    rasterCenterCoverage,
    orderedDither,
    false
  )

  def this(
      config: GpuConfig,
      f: FragmentShaderConfig,
      g: GraphicsConfig,
      nativeAdvanced: Boolean,
      geometryInput: Boolean,
      sampleShading: Boolean,
      primitiveIdInput: Boolean
  ) =
    this(config, f, g, nativeAdvanced, geometryInput, sampleShading, primitiveIdInput, false)

  require(!geometryMaskControl || geometryInput, "GS pixel-mask transport requires geometry provenance")

  // Preserve the previous full JVM constructor; it never enables ABI8/9.
  def this(
      config: GpuConfig,
      f: FragmentShaderConfig,
      g: GraphicsConfig,
      nativeAdvanced: Boolean,
      geometryInput: Boolean,
      sampleShading: Boolean
  ) =
    this(config, f, g, nativeAdvanced, geometryInput, sampleShading, false)

  val io = IO(new Bundle {
    val in = Flipped(Decoupled(new TypedFragmentImageStateRequest))
    val out = Decoupled(new TypedFragmentImageStateResult(f, fragmentBuffersAvailable))
    val memoryRequest = Decoupled(new ComputeMemoryRequest(config, 64, 4))
    val memoryResponse = Flipped(Decoupled(new ComputeMemoryResponse(64, 4)))
    val invalidate = Input(Bool()); val cancel = Input(Bool()); val busy = Output(Bool())
  })
  private object State extends ChiselEnum {
    val idle, stateOffer, stateWait, imageOffer, imageWait, finish, complete = Value
  }
  private val phase = RegInit(State.idle)
  private val stateReader = Module(
    new TypedFragmentStateReader(
      config,
      f,
      g,
      imageAvailable = true,
      nativeAdvanced = nativeAdvanced,
      geometryInput = geometryInput,
      sampleShading = sampleShading,
      primitiveIdInput = primitiveIdInput,
      geometryMaskControl = geometryMaskControl,
      fragmentInterpolationAvailable = fragmentInterpolationAvailable,
      rasterSampleMask = rasterSampleMask,
      rasterCenterCoverage = rasterCenterCoverage,
      orderedDither = orderedDither,
      fragmentBuffersAvailable = fragmentBuffersAvailable
    )
  )
  private val imageReader = Module(new ShaderImagePublicationReader(config, fragmentBuffersAvailable))
  private val request = Reg(new TypedFragmentImageStateRequest)
  private val state = Reg(new TypedFragmentState(f))
  private val image = Reg(new ShaderImageTask)
  private val buffers = Option.when(fragmentBuffersAvailable)(Reg(new FragmentBufferTasks))

  // Reject virtual overlap with the state arena or any active engine's writable scratch.
  private def overlapsState(s: TypedFragmentState, base: UInt, limit: UInt): Bool = {
    val arena = request.state.arena
    (base < arena.limit && limit > arena.base) || (0 until TypedFragmentStateLayout.engines)
      .map { e =>
        val view = TypedFragmentStateLayout.scratch(s, e)
        e.U < s.engineCount && base < view.limit && limit > view.base
      }
      .reduce(_ || _)
  }
  private val aliasRoot = if (fragmentBuffersAvailable) {
    val s = stateReader.io.result.bits.state
    s.image.version === 2.U && overlapsState(s, s.image.address, s.image.address +& 64.U)
  } else false.B
  private val aliasTables = imageReader.io.out.bits.fragmentBuffers
    .map { b =>
      val t = imageReader.io.out.bits.task
      state.image.version === 2.U && ((t.enabled && overlapsState(state, t.table.base, t.table.limit)) ||
        (b.storage.enabled && overlapsState(state, b.storage.table.base, b.storage.table.limit)) ||
        (b.counter.enabled && overlapsState(state, b.counter.table.base, b.counter.table.limit)))
    }
    .getOrElse(false.B)
  private val status = RegInit(0.U(3.W)); private val hit = RegInit(false.B); private val lines = RegInit(0.U(4.W))
  private val cancelled = RegInit(false.B)
  private val result = Reg(new TypedFragmentImageStateResult(f, fragmentBuffersAvailable))
  private val active = phase =/= State.idle && phase =/= State.complete
  private val stop = cancelled || io.cancel
  when(active && io.cancel) { cancelled := true.B }
  io.in.ready := phase === State.idle && !io.cancel
  io.out.valid := phase === State.complete; io.out.bits := result
  io.busy := phase =/= State.idle

  stateReader.io.lookup.valid := phase === State.stateOffer
  stateReader.io.lookup.bits := request.state
  stateReader.io.result.ready := phase === State.stateWait
  stateReader.io.invalidate := io.invalidate
  // An offered child lookup remains irrevocable; cancellation follows its fire.
  stateReader.io.cancel := phase === State.stateWait && stop
  imageReader.io.in.valid := phase === State.imageOffer
  imageReader.io.in.bits.publication := state.image
  imageReader.io.in.bits.identity := request.state.arena.identity
  imageReader.io.out.ready := phase === State.imageWait
  imageReader.io.cancel := phase === State.imageWait && stop

  private val imageOwner = phase === State.imageOffer || phase === State.imageWait
  private val imageRequest = Wire(new ComputeMemoryRequest(config, 64, 4))
  imageRequest := imageReader.io.memoryRequest.bits
  io.memoryRequest.valid := Mux(imageOwner, imageReader.io.memoryRequest.valid, stateReader.io.memoryRequest.valid)
  io.memoryRequest.bits := Mux(imageOwner, imageRequest, stateReader.io.memoryRequest.bits)
  imageReader.io.memoryRequest.ready := imageOwner && io.memoryRequest.ready
  stateReader.io.memoryRequest.ready := !imageOwner && io.memoryRequest.ready
  imageReader.io.memoryResponse.valid := imageOwner && io.memoryResponse.valid && io.memoryResponse.bits.transactionId === 0.U
  imageReader.io.memoryResponse.bits := io.memoryResponse.bits
  stateReader.io.memoryResponse.valid := !imageOwner && io.memoryResponse.valid
  stateReader.io.memoryResponse.bits := io.memoryResponse.bits
  io.memoryResponse.ready := Mux(
    imageOwner,
    imageReader.io.memoryResponse.ready && io.memoryResponse.bits.transactionId === 0.U,
    stateReader.io.memoryResponse.ready
  )

  switch(phase) {
    is(State.idle) {
      when(io.in.fire) {
        request := io.in.bits; state := 0.U.asTypeOf(state); image := 0.U.asTypeOf(image)
        status := 0.U; hit := false.B; lines := 0.U; cancelled := false.B; phase := State.stateOffer
      }
    }
    is(State.stateOffer) { when(stateReader.io.lookup.fire) { phase := State.stateWait } }
    is(State.stateWait) {
      when(stateReader.io.result.fire) {
        val r = stateReader.io.result.bits
        lines := r.readLines; hit := r.hit
        when(stop) { status := 4.U; phase := State.finish }
          .elsewhen(r.status =/= 0.U || !r.stateValid) {
            status := Mux(r.status === 0.U, 1.U, r.status); phase := State.finish
          }
          .elsewhen(r.state.image.version =/= 0.U && r.state.fragment.earlyDepthSafe) {
            status := 1.U; phase := State.finish
          }
          .elsewhen(aliasRoot) { status := 2.U; phase := State.finish }
          .otherwise { state := r.state; phase := State.imageOffer }
      }
    }
    is(State.imageOffer) { when(imageReader.io.in.fire) { phase := State.imageWait } }
    is(State.imageWait) {
      when(imageReader.io.out.fire) {
        when(stop) { status := 4.U }
          .elsewhen(imageReader.io.out.bits.status =/= 0.U) { status := imageReader.io.out.bits.status }
          .elsewhen(aliasTables) { status := 2.U }
          .otherwise {
            image := imageReader.io.out.bits.task
            buffers.foreach(_ := imageReader.io.out.bits.fragmentBuffers.get)
          }
        phase := State.finish
      }
    }
    is(State.finish) {
      result := 0.U.asTypeOf(result); result.status := Mux(stop && status === 0.U, 4.U, status)
      result.stateReadLines := lines; result.stateHit := hit
      when(status === 0.U && !stop) {
        result.stateValid := true.B; result.state := state; result.image := image;
        buffers.foreach(result.fragmentBuffers.get := _)
      }
      phase := State.complete
    }
    is(State.complete) { when(io.out.fire) { phase := State.idle } }
  }
}
