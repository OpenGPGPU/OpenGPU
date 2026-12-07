package opengpu.graphics

import chisel3._
import chisel3.util._

/** The renderer supplies the original quad before sample-plane selection. Shader requests select a lane and a component
  * of this retained primitive.
  */
class FragmentInterpolationQuad(p: VertexShaderStageConfig, g: GraphicsConfig) extends Bundle {
  val primitive = new WindowPrimitive(p)
  val quad = new RasterQuad(g)
  val sampleMode = UInt(2.W)
  val linearMask = UInt((p.varyings * 4).W)
}

class FragmentInterpolationQuery(tagWidth: Int) extends Bundle {
  val tag = UInt(tagWidth.W)
  val lane = UInt(2.W)
  val component = UInt(7.W)
  val mode = UInt(2.W)
  val sampleIndex = SInt(32.W)
  val offset = Vec(2, UInt(32.W))
}

object FragmentInterpolationQueryStatus {
  val ok = 0
  val invalid = 1
  val arithmetic = 2
  val cancelled = 3
}

class FragmentInterpolationReply(tagWidth: Int) extends Bundle {
  val tag = UInt(tagWidth.W)
  val status = UInt(2.W)
  val value = UInt(32.W)
}

/** Evaluate an explicit interpolation operand for a live quad. Offsets are centre-relative and quantized to the
  * existing subpixel grid. Exact wide edges feed the same rounded FP32 perspective products and weighted component
  * operation as ordinary raster interpolation. A release waits for the posted reply; cancellation also drains accepted
  * arithmetic before another quad can bind.
  */
class FragmentInterpolationQueryUnit(p: VertexShaderStageConfig, g: GraphicsConfig, tagWidth: Int = 8) extends Module {
  require(g.subPixelBits >= 2 && g.subPixelBits <= 16)
  require(g.edgeWidth == 64 && tagWidth > 0)
  private val componentBits = log2Ceil(p.varyings * 4)

  val io = IO(new Bundle {
    val bind = Flipped(Decoupled(new FragmentInterpolationQuad(p, g)))
    val release = Flipped(Decoupled(Bool()))
    val query = Flipped(Decoupled(new FragmentInterpolationQuery(tagWidth)))
    val reply = Decoupled(new FragmentInterpolationReply(tagWidth))
    val cancel = Input(Bool())
  })

  private object Phase extends ChiselEnum {
    val idle, check, locate, located, weight, weighted, evaluate, evaluated, reply = Value
  }
  private val phase = RegInit(Phase.idle)
  private val bound = RegInit(false.B)
  private val cancelled = RegInit(false.B)
  private val retained = Reg(new FragmentInterpolationQuad(p, g))
  private val request = Reg(new FragmentInterpolationQuery(tagWidth))
  private val result = Reg(new FragmentInterpolationReply(tagWidth))

  io.bind.ready := !bound && phase === Phase.idle && !io.cancel
  io.release.ready := bound && phase === Phase.idle && !io.cancel
  io.query.ready := bound && phase === Phase.idle && !io.release.valid && !io.cancel
  io.reply.valid := phase === Phase.reply
  io.reply.bits := result

  when(io.bind.fire) { retained := io.bind.bits; bound := true.B }
  when(io.release.fire || io.cancel) { bound := false.B }
  when(io.cancel && phase =/= Phase.idle && phase =/= Phase.reply) { cancelled := true.B }
  when(io.query.fire) {
    request := io.query.bits
    result.tag := io.query.bits.tag
    cancelled := false.B
    phase := Phase.check
  }
  when(io.reply.fire) { phase := Phase.idle }

  private val stop = io.cancel || cancelled
  private def finish(status: Int, value: UInt = 0.U): Unit = {
    result.status := status.U
    result.value := value
    phase := Phase.reply
  }

  private val primitive = retained.primitive.clipped.primitive
  private val window = retained.primitive.vertices
  private val lane = retained.quad.lanes(request.lane)
  private val component = request.component(componentBits - 1, 0)
  private val slot = if (p.varyings == 1) 0.U else component(componentBits - 1, 2)
  private val channel = component(1, 0)
  private val flat = primitive.kind === 0.U || primitive.flatMask(component)
  private val linear = retained.linearMask(component)
  private val sampleCount = (1.U(3.W) << retained.sampleMode)(2, 0)
  private val singleSample = retained.sampleMode === 0.U
  private val validSample = request.sampleIndex >= 0.S && request.sampleIndex.asUInt < sampleCount
  private val sample = request.mode === FragmentInterpolationLocationMode.sample.U
  private val centroid = request.mode === FragmentInterpolationLocationMode.centroid.U
  private val offset = request.mode === FragmentInterpolationLocationMode.offset.U
  private val validOffset = request.offset.map(_(30, 0) <= "h3f000000".U).reduce(_ && _)

  private val locator = Module(new FragmentInterpolationLocationUnit)
  locator.io.in.valid := phase === Phase.locate
  locator.io.in.bits := 0.U.asTypeOf(locator.io.in.bits)
  // Work in relative coordinates so an offset never loses precision to an absolute pixel coordinate.
  private val atCenter = (sample && singleSample) || (centroid && !lane.coverageMask.orR)
  locator.io.in.bits.mode := Mux(atCenter, FragmentInterpolationLocationMode.center.U, request.mode)
  locator.io.in.bits.sampleCount := sampleCount
  locator.io.in.bits.sampleIndex := request.sampleIndex.asUInt(1, 0)
  locator.io.in.bits.coverage := lane.coverageMask
  locator.io.in.bits.offset := request.offset
  for (i <- 0 until 4; axis <- 0 until 2) {
    val positions = (0 to log2Ceil(g.maxSampleCount)).map { mode =>
      val pair = Msaa.positions(mode).lift(i).getOrElse((0, 0))
      val direction = if (axis == 0) pair._1 else pair._2
      val bits = direction match {
        case -1 => "hbe800000".U(32.W)
        case 1  => "h3e800000".U(32.W)
        case _  => 0.U(32.W)
      }
      mode.U -> bits
    }
    locator.io.in.bits.positions(i)(axis) := MuxLookup(retained.sampleMode, 0.U(32.W))(positions)
  }
  locator.io.out.ready := phase === Phase.located

  private val fixed = (0 until 2).map { axis =>
    ViewportCoordinate.fixed(ClipFloat.fromFp32(locator.io.out.bits.location(axis)), 0.S, g.subPixelBits)
  }
  private val dx = fixed(0).value(g.subPixelBits, 0).asSInt
  private val dy = fixed(1).value(g.subPixelBits, 0).asSInt
  private val lineX = window(1).screenX -& window(0).screenX
  private val lineY = window(1).screenY -& window(0).screenY
  private val line = primitive.kind === 1.U
  private val centers = Seq(lane.e0, lane.e1, lane.e2)
  private val edges = (0 until 3).map { i =>
    val a = window((i + 1) % 3)
    val b = window((i + 2) % 3)
    val lineGradientX = if (i == 0) -lineX else if (i == 1) lineX else 0.S
    val lineGradientY = if (i == 0) -lineY else if (i == 1) lineY else 0.S
    val gx = Mux(line, lineGradientX, a.screenY -& b.screenY)
    val gy = Mux(line, lineGradientY, b.screenX -& a.screenX)
    centers(i) +& ((gx * dx) +& (gy * dy))
  }
  private val selectedEdges = Reg(Vec(3, SInt(edges.head.getWidth.W)))
  private val weights = Reg(Vec(3, new ClipFloat))
  private val sum = Reg(new ClipFloat)
  private val denominator = Reg(new ClipFloat)
  private val step = Reg(UInt(3.W))
  private val vertex = Mux(step < 3.U, step(1, 0), 0.U)
  private val rawWeight = FragmentEdgeFloat(selectedEdges(vertex))

  private val math = Module(new ClipFloatStreamingAddMul(3))
  math.io.cancel := false.B
  math.io.in.valid := phase === Phase.weight && !linear
  math.io.in.bits.tag := step
  math.io.in.bits.operation := Mux(step < 3.U, ClipFloatOperation.multiply.U, ClipFloatOperation.add.U)
  math.io.in.bits.a := Mux(step < 3.U, rawWeight, Mux(step === 3.U, weights(0), sum))
  math.io.in.bits.b := Mux(
    step < 3.U,
    Mux(vertex < primitive.vertexCount, window(vertex).reciprocalW, ClipFloat.zero),
    Mux(step === 3.U, weights(1), weights(2))
  )
  math.io.out.ready := phase === Phase.weighted

  private val evaluator = Module(new ClipFloatWeightedComponent(tagWidth))
  evaluator.io.cancel := false.B
  evaluator.io.in.valid := phase === Phase.evaluate
  evaluator.io.in.bits.tag := request.tag
  evaluator.io.in.bits.weights := weights
  evaluator.io.in.bits.denominator := denominator
  for (v <- 0 until 3) {
    val bits = primitive.vertices(v).varyings(slot)(channel)
    evaluator.io.in.bits.values(v) := ClipFloat.fromFp32(Mux(v.U < primitive.vertexCount, bits, 0.U))
  }
  evaluator.io.out.ready := phase === Phase.evaluated

  switch(phase) {
    is(Phase.check) {
      val validQuad = Msaa.validModeWord(retained.sampleMode, g.maxSampleCount) && primitive.kind <= 2.U &&
        primitive.vertexCount === primitive.kind +& 1.U && primitive.varyingSlots <= p.varyings.U &&
        !(retained.linearMask >> (primitive.varyingSlots << 2)).orR &&
        !(retained.linearMask & primitive.flatMask).orR &&
        request.component < (primitive.varyingSlots << 2) && lane.area =/= 0.S &&
        (centers(0) +& centers(1) +& centers(2)) === lane.area && !(lane.coverageMask >> sampleCount).orR
      when(stop) { finish(FragmentInterpolationQueryStatus.cancelled) }
        .elsewhen(!validQuad) { finish(FragmentInterpolationQueryStatus.invalid) }
        .elsewhen(flat) { finish(FragmentInterpolationQueryStatus.ok, primitive.vertices(0).varyings(slot)(channel)) }
        .elsewhen((sample && !singleSample && !validSample) || (offset && !validOffset)) {
          finish(FragmentInterpolationQueryStatus.invalid)
        }
        .otherwise { phase := Phase.locate }
    }
    is(Phase.locate) { when(locator.io.in.fire) { phase := Phase.located } }
    is(Phase.located) {
      when(locator.io.out.fire) {
        when(stop) { finish(FragmentInterpolationQueryStatus.cancelled) }
          .elsewhen(locator.io.out.bits.status =/= 0.U || !fixed.map(_.valid).reduce(_ && _)) {
            finish(FragmentInterpolationQueryStatus.arithmetic)
          }
          .otherwise { selectedEdges := VecInit(edges); step := 0.U; phase := Phase.weight }
      }
    }
    is(Phase.weight) {
      when(linear) {
        when(stop) { finish(FragmentInterpolationQueryStatus.cancelled) }.otherwise {
          weights(vertex) := Mux(vertex < primitive.vertexCount, rawWeight, ClipFloat.zero)
          when(step === 2.U) {
            denominator := FragmentEdgeFloat(lane.area)
            phase := Phase.evaluate
          }.otherwise { step := step + 1.U }
        }
      }.elsewhen(math.io.in.fire) { phase := Phase.weighted }
    }
    is(Phase.weighted) {
      when(math.io.out.fire) {
        val response = math.io.out.bits
        assert(response.tag === step)
        when(stop) { finish(FragmentInterpolationQueryStatus.cancelled) }
          .elsewhen(response.error =/= 0.U || response.value.special =/= 0.U) {
            finish(FragmentInterpolationQueryStatus.arithmetic)
          }
          .elsewhen(step === 4.U) {
            when(response.value.significand === 0.U) { finish(FragmentInterpolationQueryStatus.arithmetic) }
              .otherwise { denominator := response.value; phase := Phase.evaluate }
          }
          .otherwise {
            when(step === 3.U) { sum := response.value }.otherwise { weights(vertex) := response.value }
            step := step + 1.U
            phase := Phase.weight
          }
      }
    }
    is(Phase.evaluate) { when(evaluator.io.in.fire) { phase := Phase.evaluated } }
    is(Phase.evaluated) {
      when(evaluator.io.out.fire) {
        val response = evaluator.io.out.bits
        assert(response.tag === request.tag)
        when(stop) { finish(FragmentInterpolationQueryStatus.cancelled) }
          .elsewhen(response.error =/= 0.U) { finish(FragmentInterpolationQueryStatus.arithmetic) }
          .otherwise { finish(FragmentInterpolationQueryStatus.ok, response.fp32) }
      }
    }
  }
}
