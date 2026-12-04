package opengpu.system

import chisel3._
import chisel3.util._
import opengpu.config.GpuConfig
import opengpu.core.memory.{ComputeMemoryRequest, ComputeMemoryResponse}
import opengpu.graphics._

/** Actual scalar/vector uniform + sample/fetch/size engines. Each selected stage retains two translated line credits.
  * Stage/tag/namespace stay frozen until all physical CU, instruction, request and writeback credits retire. This is a
  * task service, not a shader-execution peer or public factory.
  */
class CheckedStageTextureCuService(
    config: GpuConfig,
    idWidth: Int,
    cus: Int,
    stages: Seq[Int],
    groupedTexture: Boolean = false
) extends Module {
  require(
    cus > 0 && stages.nonEmpty && stages.distinct == stages &&
      stages.forall(s => s >= 0 && s < SixStageTextureResources.stages)
  )
  private val ids = 1 << log2Ceil(2 * stages.size)
  val io = IO(new Bundle {
    val texture = Flipped(Vec(cus, new SharedCuTexturePort(config)))
    val grouped = if (groupedTexture) Some(new NativeRgba8TextureRendererPorts(cus, stages.size)) else None
    val namespace = Input(new SixStageTextureTaskResources)
    val uniforms = Input(Vec(stages.size, new TessellationUniformStageResources))
    val selectedStage = Input(UInt(math.max(1, log2Ceil(stages.size)).W))
    val commandId = Input(UInt(idWidth.W)); val owned = Input(UInt(cus.W));
    val taskIds = Input(Vec(cus, UInt(idWidth.W)))
    val active = Input(Bool()); val retired = Input(Bool()); val begin = Input(Bool()); val launch = Input(Bool());
    val cancel = Input(Bool())
    val memoryRequest = Decoupled(new ComputeMemoryRequest(config, 64, ids))
    val memoryResponse = Flipped(Decoupled(new ComputeMemoryResponse(64, ids)))
    val busy = Output(Bool()); val fault = Output(Bool())
  })
  private val engines = stages.map(s =>
    Module(
      new NativeShaderTextureUnit(
        config,
        s,
        groupedTexture = groupedTexture,
        uniformAvailable = true,
        sixStageTexture = true
      )
    )
  )
  private val selected = VecInit((0 until cus).map(i => io.active && io.owned(i) && io.taskIds(i) === io.commandId))
  assert(PopCount(selected) <= 1.U, "checked stage texture owner must select one physical CU")
  private val client = Reg(UInt(math.max(1, log2Ceil(cus)).W))
  private val matching = VecInit((0 until cus).map(i => selected(i) && client === i.U))
  private val discard = io.retired && !matching.asUInt.orR
  private val arb = Module(new RRArbiter(new ComputeMemoryRequest(config, 64, ids), stages.size))
  private val queued = Module(new Queue(new ComputeMemoryRequest(config, 64, ids), 2, pipe = true))
  private val pending = RegInit(0.U(ids.W))
  for ((u, index) <- engines.zipWithIndex) {
    val others = engines.zipWithIndex.filter(_._2 != index).map(_._1.io.busy).foldLeft(false.B)(_ || _)
    val enabled = io.selectedStage === index.U && !others
    u.io.in.valid := enabled && selected.asUInt.orR && Mux1H(selected, io.texture.map(_.scalar.valid))
    u.io.in.bits := Mux1H(selected, io.texture.map(_.scalar.bits))
    u.io.vectorIn.valid := enabled && selected.asUInt.orR && Mux1H(selected, io.texture.map(_.vector.valid))
    u.io.vectorIn.bits := Mux1H(selected, io.texture.map(_.vector.bits))
    when(u.io.in.fire || u.io.vectorIn.fire) { client := PriorityEncoder(selected) }
    val resources = io.namespace.stage(stages(index))
    u.io.resources := resources.resources; u.io.bindingMap.get := resources.bindingMap;
    u.io.identity := io.namespace.identity
    u.io.uniforms.get := io.uniforms(index).resources; u.io.privateBase.get := io.uniforms(index).privateBase
    u.io.privateLimit.get := io.uniforms(index).privateLimit
    // Legacy fixed-policy sampling has no permission in this new dialect.
    // Private validated producers may issue only the checked texture/uniform ISA.
    u.io.texFormat := 0.U; u.io.texBase := 0.U; u.io.texWidth := 0.U; u.io.texHeight := 0.U
    u.io.wrapClamp := false.B; u.io.coordinatePolicy := 0.U.asTypeOf(u.io.coordinatePolicy)
    u.io.texMaxLevel := 0.U; u.io.lodBias := 0.S; u.io.minLevel := 0.U
    u.io.clearParameters := io.begin || (io.launch && io.selectedStage === index.U)
    u.io.invalidate := io.launch
    u.io.cancel := u.io.busy && io.cancel
    u.io.commit.ready := discard || Mux1H(matching, io.texture.map(_.scalarWriteback.ready))
    u.io.vectorCommit.ready := discard || Mux1H(matching, io.texture.map(_.vectorWriteback.ready))
    arb.io.in(index).valid := u.io.memoryRequest.valid; arb.io.in(index).bits := u.io.memoryRequest.bits
    arb.io.in(index).bits.transactionId := index.U * 2.U + u.io.memoryRequest.bits.transactionId
    u.io.memoryRequest.ready := arb.io.in(index).ready
    u.io.memoryResponse.valid := io.memoryResponse.valid && (io.memoryResponse.bits.transactionId >> 1) === index.U
    u.io.memoryResponse.bits := io.memoryResponse.bits;
    u.io.memoryResponse.bits.transactionId := io.memoryResponse.bits.transactionId(0)
    if (groupedTexture) {
      io.grouped.get.client(index) <> u.io.grouped.get
      // The group can outlive physical CU retirement during cancellation.
      io.grouped.get.cuMask(index) := Mux(u.io.busy, UIntToOH(client, cus), 0.U)
    }
  }
  for (i <- 0 until cus) {
    val p = io.texture(i)
    p.scalar.ready := selected(i) && Mux1H(
      (0 until stages.size).map(k =>
        io.selectedStage === k.U && !engines.zipWithIndex.filter(_._2 != k).map(_._1.io.busy).foldLeft(false.B)(_ || _)
      ),
      engines.map(_.io.in.ready)
    )
    p.vector.ready := selected(i) && Mux1H(
      (0 until stages.size).map(k =>
        io.selectedStage === k.U && !engines.zipWithIndex.filter(_._2 != k).map(_._1.io.busy).foldLeft(false.B)(_ || _)
      ),
      engines.map(_.io.vectorIn.ready)
    )
    p.scalarWriteback.valid := matching(i) && engines.map(_.io.commit.valid).reduce(_ || _)
    p.scalarWriteback.bits := Mux1H(engines.map(_.io.commit.valid), engines.map(_.io.commit.bits))
    p.vectorWriteback.valid := matching(i) && engines.map(_.io.vectorCommit.valid).reduce(_ || _)
    p.vectorWriteback.bits := Mux1H(engines.map(_.io.vectorCommit.valid), engines.map(_.io.vectorCommit.bits))
  }
  queued.io.enq <> arb.io.out; io.memoryRequest <> queued.io.deq
  io.memoryResponse.ready := Mux1H(
    (0 until stages.size).map(k => (io.memoryResponse.bits.transactionId >> 1) === k.U),
    engines.map(_.io.memoryResponse.ready)
  )
  val add = Mux(io.memoryRequest.fire, UIntToOH(io.memoryRequest.bits.transactionId, ids), 0.U)
  val remove = Mux(io.memoryResponse.fire, UIntToOH(io.memoryResponse.bits.transactionId, ids), 0.U)
  pending := (pending & ~remove) | (add & ~(remove & ~pending))
  when(io.memoryRequest.fire) {
    assert(!(pending & add).orR || (remove & add).orR, "stage texture reused a physical memory credit")
  }
  when(io.memoryResponse.fire) { assert(((pending | add) & remove).orR, "unowned stage texture reply") }
  io.busy := engines.map(_.io.busy).reduce(_ || _) || queued.io.count.orR || pending.orR
  io.fault := engines.map(_.io.hardFault.get).reduce(_ || _)
  when(io.active) {
    assert(SixStageTextureTaskResources.legal(io.namespace), "stage texture namespace changed or exceeds combined96")
  }
  when(io.begin || io.launch) { assert(!io.busy, "checked stage texture launch before physical drain") }
  assert(PopCount(VecInit(engines.map(_.io.busy))) <= 1.U, "checked texture stages overlap one owner")
}
