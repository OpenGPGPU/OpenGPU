package opengpu.core.frontend.decode

import chisel3._
import chisel3.util._
import opengpu.config.GpuConfig

/** One-stage decoupled decode pipe with backpressure. */
class DecodePipe(
    config: GpuConfig = GpuConfig(),
    scalarFpuAvailable: Boolean = true,
    textureAvailable: Boolean = true,
    taskTextureAvailability: Boolean = false,
    nativeResourcesAvailable: Boolean = true,
    nativeUniformsAvailable: Boolean = false,
    imageAvailable: Boolean = false,
    storageAvailable: Boolean = false,
    computeUniformAvailable: Boolean = false,
    geometryAvailable: Boolean = false,
    computeTextureAvailable: Boolean = false,
    atomicCounterAvailable: Boolean = false,
    tessellationAvailable: Boolean = false,
    imageAtomicAvailable: Boolean = false,
    storageAtomicAvailable: Boolean = false,
    evaluationPatchAvailable: Boolean = false,
    tessellationInfoAvailable: Boolean = false,
    fragmentInterpolationAvailable: Boolean = false
) extends Module {
  // Preserve the previous full JVM constructor for frozen default-off callers.
  def this(
      config: GpuConfig,
      scalarFpuAvailable: Boolean,
      textureAvailable: Boolean,
      taskTextureAvailability: Boolean,
      nativeResourcesAvailable: Boolean,
      nativeUniformsAvailable: Boolean,
      imageAvailable: Boolean,
      storageAvailable: Boolean,
      computeUniformAvailable: Boolean,
      geometryAvailable: Boolean,
      computeTextureAvailable: Boolean,
      atomicCounterAvailable: Boolean,
      tessellationAvailable: Boolean,
      imageAtomicAvailable: Boolean,
      storageAtomicAvailable: Boolean,
      evaluationPatchAvailable: Boolean
  ) =
    this(
      config,
      scalarFpuAvailable,
      textureAvailable,
      taskTextureAvailability,
      nativeResourcesAvailable,
      nativeUniformsAvailable,
      imageAvailable,
      storageAvailable,
      computeUniformAvailable,
      geometryAvailable,
      computeTextureAvailable,
      atomicCounterAvailable,
      tessellationAvailable,
      imageAtomicAvailable,
      storageAtomicAvailable,
      evaluationPatchAvailable,
      false
    )

  val io = IO(
    new DecodePipeIO(
      config,
      taskTextureAvailability,
      imageAvailable,
      storageAvailable,
      computeUniformAvailable,
      geometryAvailable,
      computeTextureAvailable,
      atomicCounterAvailable,
      tessellationAvailable,
      evaluationPatchAvailable,
      tessellationInfoAvailable,
      fragmentInterpolationAvailable
    )
  )

  val decoder = Module(
    new FullInstructionDecoder(
      config,
      scalarFpuAvailable,
      textureAvailable,
      taskTextureAvailability,
      nativeResourcesAvailable,
      nativeUniformsAvailable,
      imageAvailable,
      storageAvailable,
      computeUniformAvailable,
      geometryAvailable,
      computeTextureAvailable,
      atomicCounterAvailable,
      tessellationAvailable,
      imageAtomicAvailable,
      storageAtomicAvailable,
      evaluationPatchAvailable,
      tessellationInfoAvailable,
      fragmentInterpolationAvailable
    )
  )
  if (imageAvailable) { decoder.io.imageEnabled.get := io.imageEnabled.get }
  if (storageAvailable) { decoder.io.storageEnabled.get := io.storageEnabled.get }
  if (computeUniformAvailable) { decoder.io.computeUniformEnabled.get := io.computeUniformEnabled.get }
  if (geometryAvailable) { decoder.io.geometryEnabled.get := io.geometryEnabled.get }
  if (tessellationAvailable) { decoder.io.tessellationEnabled.get := io.tessellationEnabled.get }
  if (evaluationPatchAvailable) { decoder.io.evaluationPatchEnabled.get := io.evaluationPatchEnabled.get }
  if (tessellationInfoAvailable) { decoder.io.tessellationInfoEnabled.get := io.tessellationInfoEnabled.get }
  io.fragmentInterpolationEnabled.foreach(decoder.io.fragmentInterpolationEnabled.get := _)
  if (computeTextureAvailable) { decoder.io.computeTextureEnabled.get := io.computeTextureEnabled.get }
  if (atomicCounterAvailable) { decoder.io.atomicCounterEnabled.get := io.atomicCounterEnabled.get }
  if (taskTextureAvailability) { decoder.io.textureEnabled.get := io.textureEnabled.get }
  if (taskTextureAvailability) { decoder.io.nativeResourcesEnabled.get := io.nativeResourcesEnabled.get }
  if (taskTextureAvailability) { decoder.io.uniformResourcesEnabled.get := io.uniformResourcesEnabled.get }
  decoder.io.instruction := io.in.bits.instruction

  val outputValid = RegInit(false.B)
  val outputBits = Reg(new DecodeResponse(config))
  val outputIsFpu =
    !outputBits.instructionAccessFault &&
      outputBits.decoded.executionType === ExecutionType.fpu
  val outputIsVector =
    !outputBits.instructionAccessFault &&
      outputBits.decoded.executionType === ExecutionType.vector
  val selectedReady = Mux(
    outputIsFpu,
    io.fpuOut.ready,
    Mux(outputIsVector, io.vectorOut.ready, io.scalarOut.ready)
  )
  val canAccept = !outputValid || selectedReady

  io.in.ready := canAccept
  when(canAccept) {
    outputValid := io.in.valid
    when(io.in.valid) {
      outputBits.instruction := io.in.bits.instruction
      outputBits.pc := io.in.bits.pc
      outputBits.warpId := io.in.bits.warpId
      outputBits.activeMask := io.in.bits.activeMask
      outputBits.instructionAccessFault := io.in.bits.instructionAccessFault
      outputBits.instructionPageFault := io.in.bits.instructionPageFault
      outputBits.executionFault := io.in.bits.executionFault
      outputBits.decoded := decoder.io.decoded
    }
  }

  io.scalarOut.valid := outputValid && !outputIsFpu && !outputIsVector
  io.scalarOut.bits.instruction := outputBits.instruction
  io.scalarOut.bits.pc := outputBits.pc
  io.scalarOut.bits.warpId := outputBits.warpId
  io.scalarOut.bits.activeMask := outputBits.activeMask
  io.scalarOut.bits.instructionAccessFault :=
    outputBits.instructionAccessFault
  io.scalarOut.bits.instructionPageFault := outputBits.instructionPageFault
  io.scalarOut.bits.executionFault := outputBits.executionFault
  io.scalarOut.bits.executionType := outputBits.decoded.executionType
  io.scalarOut.bits.illegalInstruction :=
    outputBits.decoded.illegalInstruction && !outputBits.instructionAccessFault
  io.scalarOut.bits.decoded := outputBits.decoded.scalar

  io.fpuOut.valid := outputValid && outputIsFpu
  io.fpuOut.bits.instruction := outputBits.instruction
  io.fpuOut.bits.pc := outputBits.pc
  io.fpuOut.bits.warpId := outputBits.warpId
  io.fpuOut.bits.activeMask := outputBits.activeMask
  io.fpuOut.bits.decoded := outputBits.decoded.fpu

  io.vectorOut.valid := outputValid && outputIsVector
  io.vectorOut.bits.instruction := outputBits.instruction
  io.vectorOut.bits.pc := outputBits.pc
  io.vectorOut.bits.warpId := outputBits.warpId
  io.vectorOut.bits.activeMask := outputBits.activeMask
  io.vectorOut.bits.decoded := outputBits.decoded.vector
}
