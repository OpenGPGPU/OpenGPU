package opengpu.graphics.tessellation

import chisel3._
import chisel3.util._
import chisel3.util.experimental.BoringUtils
import scala.collection.mutable.ArrayBuffer
import scala.util.DynamicVariable

/** Simulation pins for holding a real patch SRAM reply across graphics cancellation. */
class TessellationPatchReplyTestIO extends Bundle {
  val holdInputWrite = Input(Bool())
  val holdEvaluationRead = Input(Bool())
  val rejectHeldAccess = Input(Bool())
  val cancelGeometry = Input(Bool())
  val reply = Output(Valid(new TessellationContextReply))
  val replyAccepted = Output(Bool())
  val inputSealed = Output(Bool())
}

private[opengpu] object TessellationPatchReplyQualification {
  final case class Control(holdReply: Bool, rejectRequest: Bool)

  private class Observation extends Bundle {
    val reply = Valid(new TessellationContextReply)
    val replyAccepted = Bool()
    val inputSealed = Bool()
  }

  private final class Probe(val port: TessellationPatchReplyTestIO) {
    val observations = ArrayBuffer.empty[Observation]

    def connect(): Unit = {
      require(observations.size == 3, "joint patch reply qualification requires all three tessellation domains")
      val domains = observations.toSeq.map(signal => BoringUtils.bore(signal))
      val valid = VecInit(domains.map(_.reply.valid))
      assert(PopCount(valid) <= 1.U, "only the active domain may produce a patch reply")
      port.reply := Mux1H(domains.map(domain => domain.reply.valid -> domain.reply))
      port.replyAccepted := domains.map(_.replyAccepted).reduce(_ || _)
      port.inputSealed := domains.map(_.inputSealed).reduce(_ || _)
    }
  }

  // Scope the taps to construction of the joint geometry parent. Other patch
  // stores in the same factory keep their normal interfaces.
  private val active = new DynamicVariable[Option[Probe]](None)

  def withPort[A](port: Option[TessellationPatchReplyTestIO])(build: => A): A = port match {
    case Some(io) =>
      val probe = new Probe(io)
      val dut = active.withValue(Some(probe))(build)
      probe.connect()
      dut
    case None => build
  }

  def attach(
      inputRequest: Bool,
      inspectionRequest: Bool,
      replyAvailable: Bool,
      reply: DecoupledIO[TessellationContextReply],
      inputSealed: Bool
  ): Option[Control] = active.value.map { probe =>
    val input = reply.bits.source === 0.U
    val inspection = reply.bits.source === 2.U
    val observed = Wire(new Observation)
    observed.reply.valid := replyAvailable && (input || inspection)
    observed.reply.bits := reply.bits
    observed.replyAccepted := reply.fire && (input || inspection)
    observed.inputSealed := inputSealed
    probe.observations += observed

    // Set the hold before submission. Only accepted SRAM requests can
    // produce these replies. Do not interfere with TCS invocation traffic.
    val holdInput = BoringUtils.bore(probe.port.holdInputWrite)
    val holdInspection = BoringUtils.bore(probe.port.holdEvaluationRead)
    val reject = BoringUtils.bore(probe.port.rejectHeldAccess)
    Control(
      (holdInput && input) || (holdInspection && inspection),
      reject && ((holdInput && inputRequest) || (holdInspection && inspectionRequest))
    )
  }
}
