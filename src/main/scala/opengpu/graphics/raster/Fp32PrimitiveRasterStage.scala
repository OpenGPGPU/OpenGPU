package opengpu.graphics

import chisel3._
import chisel3.util._

/** Privately owns one window primitive through raster scan, interpolation and final quad/completion drain. Cancellation
  * drains the raster's offered and queued candidates; it never flushes the raster or posted arithmetic. Bounding
  * rejection happens in signed64 before narrowing to raster inputs. Overlapping unrepresentable/unsafe coordinates
  * report numeric status7. Point/line coverage shares this owner and its spatial interpolation engine. Shader ABI v2
  * carries point size and point coordinates through this owner. Unrepresentable guard-band coordinates still require
  * reconstruction.
  */
class Fp32PrimitiveRasterStage(
    p: VertexShaderStageConfig = VertexShaderStageConfig(),
    g: GraphicsConfig = GraphicsConfig(),
    trianglesOnly: Boolean = false,
    interpolationContexts: Int = 8,
    sampleShading: Boolean = false,
    retainInterpolation: Boolean = false,
    rasterSampleMask: Boolean = false
) extends Module {
  require(!rasterSampleMask || sampleShading)
  require(interpolationContexts >= 2 && interpolationContexts <= 8 && isPow2(interpolationContexts))
  require(g.subPixelBits >= 2 && g.subPixelBits <= 16)
  require(g.screenWidth >= 1 && g.screenWidth <= 65535 && g.screenHeight >= 1 && g.screenHeight <= 65535)
  require(
    (BigInt(g.screenWidth) << g.subPixelBits) < (BigInt(1) << 31) && (BigInt(
      g.screenHeight
    ) << g.subPixelBits) < (BigInt(1) << 31)
  )
  val io = IO(new Bundle {
    val in = Flipped(Decoupled(new Fp32TriangleRasterRequest(p)))
    val perSample = if (sampleShading) Some(Input(Bool())) else None
    val rasterMask = Option.when(rasterSampleMask)(Input(UInt(5.W)))
    val out = Decoupled(new Fp32RasterizedQuad(p, g, retainInterpolation))
    val completion = Decoupled(new Fp32TriangleRasterCompletion)
    val cancel = Input(Bool()); val busy = Output(Bool())
  })
  private object State extends ChiselEnum {
    val idle, validate, bounds, boundsCarries, boundsExpand, boundsCheck, offsetOffer, offsetWait, launch, run, finish,
        complete = Value
  }
  private val phase = RegInit(State.idle); private val descriptor = Reg(new Fp32TriangleRasterRequest(p))
  private val perSample = if (sampleShading) Some(RegInit(false.B)) else None
  when(io.in.fire) { perSample.foreach(_ := io.perSample.get) }
  private val rasterMask = io.rasterMask.map(mask => RegEnable(mask, io.in.fire))
  private val boundsMin = Reg(Vec(2, SInt(64.W))); private val boundsMax = Reg(Vec(2, SInt(64.W)))
  private val boundsMargin = Reg(UInt(24.W)); private val boundsLimits = Reg(Vec(4, SInt(65.W)))
  private val boundsEmpty = Reg(Bool()); private val boundsNarrowed = Reg(Bool())
  private val boundsGenerate = Reg(Vec(6, UInt(4.W))); private val boundsPropagate = Reg(Vec(6, UInt(4.W)))
  private val expandedBounds = Reg(Vec(6, SInt(65.W)))
  // Register short carry-group summaries separately from extrema selection.
  // All comparisons remain signed65, including +/-2^63 plus the point margin.
  private val boundsA =
    Seq(boundsMax(0), boundsMin(0), boundsMax(1), boundsMin(1), boundsMax(0), boundsMax(1)).map(_.pad(65).asUInt)
  private val boundsSubtract = Seq(false, true, false, true, true, true)
  private val boundsB =
    Seq.fill(4)(boundsMargin.pad(65)) ++ Seq(boundsMin(0).pad(65).asUInt, boundsMin(1).pad(65).asUInt)
  private val boundsAddends = boundsB.zip(boundsSubtract).map { case (b, subtract) => if (subtract) ~b else b }
  private val nextBounds = boundsA.indices.map { k =>
    var carry: Bool = boundsSubtract(k).B
    val parts = (0 until 5).map { i =>
      val lo = i * 16; val size = math.min(16, 65 - lo)
      val sum = (boundsA(k)(lo + size - 1, lo) +& boundsAddends(k)(lo + size - 1, lo) + carry.asUInt)(size - 1, 0)
      if (i < 4) carry = boundsGenerate(k)(i) || (boundsPropagate(k)(i) && carry)
      sum
    }
    Cat(parts.reverse).asSInt
  }
  private val result = Reg(new Fp32TriangleRasterCompletion); private val status = RegInit(0.U(3.W))
  private val launched = RegInit(false.B); private val empty = RegInit(false.B)
  private val raw = RegInit(0.U(32.W)); private val discarded = RegInit(0.U(32.W));
  private val exported = RegInit(0.U(34.W))
  private val covered = RegInit(0.U(36.W)); private val helpers = RegInit(0.U(36.W));
  private val samples = RegInit(0.U(38.W))
  private val operations = RegInit(0.U(48.W)); private val arithmeticFlags = RegInit(0.U(5.W));
  private val packingFlags = RegInit(0.U(5.W))
  private val fault = RegInit(false.B); private val faultX = RegInit(0.S(32.W));
  private val faultY = RegInit(0.S(32.W)); private val faultLane = RegInit(0.U(2.W))
  private val coordinates = Module(
    new Queue(
      new Bundle {
        val x = SInt(32.W); val y = SInt(32.W)
        val originalQuad = if (retainInterpolation) Some(new RasterQuad(g)) else None
      },
      interpolationContexts
    )
  )
  private val raster = Module(new TriangleRasterizer(g, quadMode = true, pixelCenter = true))
  private val interpolation = Module(new Fp32StreamingFragmentInterpolator(p, g, contexts = interpolationContexts))
  private val offset = Module(new PolygonDepthOffset(g.subPixelBits))
  private val arithmetic = Module(new ClipFloatArithmetic())
  private val depthOffset = Reg(new ClipFloat)
  private val offsetService = phase === State.offsetOffer || phase === State.offsetWait
  arithmetic.io.in <> offset.io.mathRequest
  offset.io.mathResponse <> arithmetic.io.out
  arithmetic.io.cancel := offset.io.mathCancel
  private val small = if (trianglesOnly) None else Some(Module(new PointLineRasterizer(g)))
  private val candidate = Wire(Decoupled(new RasterQuad(g)))
  private val rasterReady = Wire(Bool()); private val rasterFault = WireDefault(false.B)
  private val primitive = descriptor.primitive.clipped.primitive; private val settings = descriptor.state
  private val shaderSize = primitive.vertices(0).pointSize
  private val selectedPointSize = Mux(
    primitive.vertices(0).pointSizeWritten,
    Mux(shaderSize(31) || Fp32ViewportState.nan(shaderSize) || shaderSize === 0.U, "h3f800000".U, shaderSize),
    settings.pointSize
  )
  private val active = phase =/= State.idle && phase =/= State.complete
  private val interpolationFault = interpolation.io.completion.valid && interpolation.io.completion.bits.status =/= 0.U
  private val stop = status =/= 0.U || io.cancel || interpolationFault
  offset.io.in.valid := phase === State.offsetOffer; offset.io.in.bits := 0.U.asTypeOf(offset.io.in.bits)
  offset.io.in.bits.identity := primitive.identity; offset.io.in.bits.sequence := primitive.sequence;
  offset.io.in.bits.primitiveId := primitive.primitiveId
  offset.io.in.bits.enabled := descriptor.depthOffset.enabled; offset.io.in.bits.primitiveKind := primitive.kind
  offset.io.in.bits.factor := descriptor.depthOffset.factor; offset.io.in.bits.units := descriptor.depthOffset.units
  offset.io.in.bits.resolution := descriptor.depthOffset.resolution
  for (i <- 0 until 3) {
    offset.io.in.bits.x(i) := descriptor.primitive.vertices(i).screenX(31, 0).asSInt
    offset.io.in.bits.y(i) := descriptor.primitive.vertices(i).screenY(31, 0).asSInt;
    offset.io.in.bits.depth(i) := descriptor.primitive.vertices(i).windowDepth
  }
  offset.io.cancel := phase === State.offsetWait && stop; offset.io.out.ready := phase === State.offsetWait
  io.in.ready := phase === State.idle && !io.cancel; io.busy := phase =/= State.idle
  raster.io.draw.valid := phase === State.launch
  for (i <- 0 until 3) {
    val v = Seq(raster.io.draw.bits.v0, raster.io.draw.bits.v1, raster.io.draw.bits.v2)(i)
    v.x := descriptor.primitive.vertices(i).screenX(31, 0).asSInt;
    v.y := descriptor.primitive.vertices(i).screenY(31, 0).asSInt
  }
  raster.io.cullMode := Mux(
    !settings.frontFaceCCW &&
      (settings.cullMode === 1.U || settings.cullMode === 2.U),
    3.U - settings.cullMode,
    settings.cullMode
  )
  raster.io.sampleMode := settings.sampleMode; raster.io.screenW := settings.screenW;
  raster.io.screenH := settings.screenH
  raster.io.scissorEnable := settings.scissorEnable; raster.io.scissorMinX := settings.scissorMinX;
  raster.io.scissorMinY := settings.scissorMinY
  raster.io.scissorMaxX := settings.scissorMaxX; raster.io.scissorMaxY := settings.scissorMaxY;
  raster.io.pixel.ready := true.B
  private val triangle = primitive.kind === 2.U
  candidate.valid := raster.io.quad.valid; candidate.bits := raster.io.quad.bits;
  raster.io.quad.ready := candidate.ready
  rasterReady := raster.io.draw.ready
  small.foreach { r =>
    r.io.in.valid := phase === State.launch && !triangle; r.io.in.bits := 0.U.asTypeOf(r.io.in.bits)
    r.io.in.bits.point := primitive.kind === 0.U; r.io.in.bits.state := settings;
    r.io.in.bits.state.pointSize := selectedPointSize
    r.io.in.bits.x0 := descriptor.primitive.vertices(0).screenX(31, 0).asSInt;
    r.io.in.bits.y0 := descriptor.primitive.vertices(0).screenY(31, 0).asSInt
    r.io.in.bits.x1 := descriptor.primitive.vertices(1).screenX(31, 0).asSInt;
    r.io.in.bits.y1 := descriptor.primitive.vertices(1).screenY(31, 0).asSInt
    r.io.cancel := phase === State.run && stop; r.io.out.ready := candidate.ready && !triangle
    raster.io.draw.valid := phase === State.launch && triangle
    candidate.valid := Mux(triangle, raster.io.quad.valid, r.io.out.valid);
    candidate.bits := Mux(triangle, raster.io.quad.bits, r.io.out.bits)
    raster.io.quad.ready := candidate.ready && triangle
    rasterReady := Mux(triangle, raster.io.draw.ready, !r.io.busy)
    rasterFault := phase === State.run && !triangle && r.io.fault
  }
  private val plane = Wire(Decoupled(new FragmentSamplePlane(g, retainInterpolation)))
  private val maskedQuad = WireDefault(candidate.bits)
  rasterMask.foreach { word =>
    when(word(4)) {
      for (i <- 0 until 4) {
        val mask = candidate.bits.lanes(i).coverageMask & word(3, 0)
        maskedQuad.lanes(i).coverageMask := mask
        maskedQuad.lanes(i).covered := mask.orR
      }
    }
  }
  private val maskedOut = rasterMask.map(_(4) && !maskedQuad.lanes.map(_.covered).reduce(_ || _)).getOrElse(false.B)
  private val planes =
    if (sampleShading) Some(Module(new FragmentSamplePlaneSequencer(g, retainInterpolation))) else None
  planes match {
    case Some(owner) =>
      owner.io.in.valid := phase === State.run && !stop && !rasterFault && candidate.valid && !maskedOut
      owner.io.in.bits.quad := maskedQuad; owner.io.in.bits.sampleMode := settings.sampleMode;
      owner.io.in.bits.enable := perSample.get
      candidate.ready := phase === State.run && (stop || rasterFault || maskedOut || owner.io.in.ready)
      plane <> owner.io.out; owner.io.cancel := active && (stop || rasterFault)
    case None =>
      plane.valid := candidate.valid; plane.bits.quad := candidate.bits; plane.bits.perSample := false.B;
      plane.bits.sampleId := 0.U
      plane.bits.originalCoverage.foreach(_ := VecInit(candidate.bits.lanes.map(_.coverageMask)))
      candidate.ready := phase === State.run && (stop || rasterFault || plane.ready)
  }
  interpolation.io.in.valid := phase === State.run && !stop && !rasterFault && plane.valid && interpolation.io.in.ready
  interpolation.io.in.bits.primitive := descriptor.primitive; interpolation.io.in.bits.quad := plane.bits.quad
  interpolation.io.in.bits.sampleLocation.valid := plane.bits.perSample
  interpolation.io.in.bits.sampleLocation.bits := plane.bits.sampleId
  plane.ready := phase === State.run && (stop || rasterFault || interpolation.io.in.ready)
  interpolation.io.in.bits.pointSize := selectedPointSize
  interpolation.io.in.bits.sampleDepthEnable := !plane.bits.perSample;
  interpolation.io.in.bits.sampleMode := settings.sampleMode
  interpolation.io.in.bits.centroidMask := Mux(plane.bits.perSample, 0.U, descriptor.centroidMask)
  interpolation.io.in.bits.linearMask := descriptor.linearMask
  interpolation.io.in.bits.depthRoundTowardZero := descriptor.depthRoundTowardZero
  interpolation.io.in.bits.depthOffset := depthOffset
  interpolation.io.cancel := active && (stop || rasterFault); interpolation.io.completion.ready := phase === State.run
  io.out.valid := interpolation.io.out.valid; io.out.bits.values := interpolation.io.out.bits;
  interpolation.io.out.ready := io.out.ready
  io.out.bits.frontFacing := Mux(triangle, (raster.io.planeArea >= 0.S) === settings.frontFaceCCW, true.B);
  io.out.bits.sampleMode := settings.sampleMode
  io.out.bits.interpolation.foreach { context =>
    context.primitive := descriptor.primitive
    context.quad := coordinates.io.deq.bits.originalQuad.get
    context.sampleMode := settings.sampleMode
    context.linearMask := descriptor.linearMask
    io.out.bits.polygonCoverage.get := 0.U.asTypeOf(io.out.bits.polygonCoverage.get)
    if (rasterSampleMask && p.clipPolygonCoverage) {
      val polygon = descriptor.primitive.clipPolygon.get
      val usePolygon = polygon.count >= 4.U && polygon.count <= PrimitiveClipStage.MaxVertices.U &&
        polygon.parts.orR && !io.out.bits.values.perSample && settings.sampleMode =/= 0.U
      io.out.bits.polygonCoverage.get.valid := usePolygon
      val offsets = Seq((-1, -1), (1, -1), (-1, 1), (1, 1))
      val quarter = (BigInt(1) << (g.subPixelBits - 2)).S
      val center = (BigInt(1) << (g.subPixelBits - 1)).S
      val lanes = context.quad.lanes
      val front = raster.io.planeArea > 0.S
      val partCoverage = (0 until PrimitiveClipStage.MaxVertices - 2).map { index =>
        val points = Seq(polygon.points(0), polygon.points(index + 1), polygon.points(index + 2))
        val edges = points.zip(points.tail :+ points.head).map { case (from, to) =>
          val a = from.y -& to.y
          val b = to.x -& from.x
          val c = (from.x * to.y) -& (to.x * from.y)
          val topLeft = Mux(front, a < 0.S || (a === 0.S && b < 0.S), a > 0.S || (a === 0.S && b > 0.S))
          (a, b, c, topLeft)
        }
        lanes.map { lane =>
          val x = (lane.x << g.subPixelBits) +& center
          val y = (lane.y << g.subPixelBits) +& center
          val visible = lane.x >= 0.S && lane.y >= 0.S &&
            lane.x < settings.screenW.zext && lane.y < settings.screenH.zext &&
            (!settings.scissorEnable ||
              (lane.x >= settings.scissorMinX.zext && lane.x < settings.scissorMaxX.zext &&
                lane.y >= settings.scissorMinY.zext && lane.y < settings.scissorMaxY.zext))
          val edgeValues = edges.map { case (a, b, c, topLeft) =>
            (((a * x) +& (b * y)) +& c, a * quarter, b * quarter, topLeft)
          }
          VecInit((0 until g.maxSampleCount).map { sample =>
            val (dx, dy) = offsets(sample)
            val inside = edgeValues
              .map { case (value, fx, fy, topLeft) =>
                val addedX = if (dx < 0) value -& fx else value +& fx
                val addedY = if (dy < 0) addedX -& fy else addedX +& fy
                val atSample = if (sample == 1) Mux(settings.sampleMode === 1.U, addedX +& fy, addedY) else addedY
                Mux(front, atSample > 0.S, atSample < 0.S) || (atSample === 0.S && topLeft)
              }
              .reduce(_ && _)
            polygon.parts(index) && visible && sample.U < (1.U << settings.sampleMode) && inside
          }).asUInt
        }
      }
      for (lane <- 0 until 4) {
        val coverage = partCoverage.map(_(lane)).reduce(_ | _)
        io.out.bits.polygonCoverage.get.bits(lane) := Mux(rasterMask.get(4), coverage & rasterMask.get(3, 0), coverage)
      }
    }
    when(io.out.valid) { assert(coordinates.io.deq.valid, "quad lost its interpolation context") }
  }
  when(candidate.fire) { raw := raw + 1.U; when(stop || rasterFault || maskedOut) { discarded := discarded + 1.U } }
  coordinates.io.enq.valid := interpolation.io.in.fire
  coordinates.io.enq.bits.x := plane.bits.quad.lanes(0).x; coordinates.io.enq.bits.y := plane.bits.quad.lanes(0).y
  coordinates.io.enq.bits.originalQuad.foreach { raw =>
    raw := plane.bits.quad
    for (i <- 0 until 4) {
      val mask = plane.bits.originalCoverage.get(i)
      raw.lanes(i).coverageMask := mask
      raw.lanes(i).covered := mask.orR
    }
  }
  coordinates.io.deq.ready := interpolation.io.completion.fire
  when(interpolation.io.in.fire) { assert(coordinates.io.enq.ready, "interpolation coordinate credit overflow") }
  when(interpolation.io.completion.fire) {
    assert(coordinates.io.deq.valid, "interpolation completion lost coordinates")
  }
  when(rasterFault && status === 0.U && !io.cancel) { status := 7.U; fault := true.B }
  when(io.out.fire) {
    exported := exported + 1.U; covered := covered + PopCount(io.out.bits.values.lanes.map(_.covered))
    helpers := helpers + (4.U - PopCount(io.out.bits.values.lanes.map(_.covered)))
    samples := samples + io.out.bits.values.lanes.map(l => PopCount(l.coverageMask)).reduce(_ +& _)
  }
  when(interpolation.io.completion.fire) {
    val r = interpolation.io.completion.bits
    operations := operations + r.arithmeticOperations; arithmeticFlags := arithmeticFlags | r.arithmeticStatus;
    packingFlags := packingFlags | r.packingStatus
    when(r.status =/= 0.U && status === 0.U && !io.cancel) {
      status := r.status; fault := true.B; faultX := coordinates.io.deq.bits.x; faultY := coordinates.io.deq.bits.y;
      faultLane := r.faultLane
    }
  }
  switch(phase) {
    is(State.idle) {
      when(io.in.fire) {
        descriptor := io.in.bits; status := 0.U; launched := false.B; empty := false.B; raw := 0.U; discarded := 0.U;
        exported := 0.U
        covered := 0.U; helpers := 0.U; samples := 0.U; operations := 0.U; arithmeticFlags := 0.U; packingFlags := 0.U
        fault := false.B; faultX := 0.S; faultY := 0.S; faultLane := 0.U; phase := State.validate
        depthOffset := ClipFloat.zero
      }
    }
    is(State.validate) {
      val topology = MuxLookup(primitive.kind, false.B)(
        Seq(
          0.U -> (primitive.topology === 0.U),
          1.U -> (primitive.topology >= 1.U && primitive.topology <= 3.U),
          2.U -> (primitive.topology >= 4.U && primitive.topology <= 6.U)
        )
      )
      val metadata =
        primitive.kind <= 2.U && (!trianglesOnly.B || primitive.kind === 2.U) && primitive.vertexCount === primitive.kind +& 1.U && topology && primitive.provokingVertex < primitive.vertexCount &&
          primitive.varyingSlots <= p.varyings.U && !(primitive.flatMask >> (primitive.varyingSlots << 2)).orR &&
          !(descriptor.centroidMask >> (primitive.varyingSlots << 2)).orR &&
          !(descriptor.linearMask >> (primitive.varyingSlots << 2)).orR &&
          !(descriptor.linearMask & primitive.flatMask).orR &&
          descriptor.primitive.clipped.partCount >= 1.U && descriptor.primitive.clipped.partCount <= 7.U && descriptor.primitive.clipped.partIndex < descriptor.primitive.clipped.partCount
      val records = (0 until 3)
        .map { i =>
          val v = descriptor.primitive.vertices(i); val r = primitive.vertices(i)
          i.U >= primitive.vertexCount || (v.fixedValid && !descriptor.primitive.guardBandRequired &&
            r.identity.asUInt === primitive.identity.asUInt && r.instanceId === primitive.instanceId && r.baseInstance === primitive.baseInstance && !r.restart &&
            ClipFloat.legal(
              v.reciprocalW
            ) && v.reciprocalW.special === 0.U && !v.reciprocalW.negative && v.reciprocalW.significand =/= 0.U &&
            v.windowDepth(30, 23) =/= 255.U && !PrimitiveClipStage
              .less(v.windowDepth, 0.U) && !PrimitiveClipStage.less("h3f800000".U, v.windowDepth))
        }
        .reduce(_ && _)
      when(stop) { phase := State.finish }
        .elsewhen(
          !Fp32RasterState.legal(settings, g) || !metadata || !records ||
            (triangle && !PolygonDepthOffsetBinding.legal(descriptor.depthOffset))
        ) { status := 1.U; phase := State.finish }
        .otherwise { phase := State.bounds }
    }
    is(State.bounds) {
      val xs = descriptor.primitive.vertices.zipWithIndex.map { case (v, i) =>
        Mux(i.U < primitive.vertexCount, v.screenX, descriptor.primitive.vertices(0).screenX)
      }
      val ys = descriptor.primitive.vertices.zipWithIndex.map { case (v, i) =>
        Mux(i.U < primitive.vertexCount, v.screenY, descriptor.primitive.vertices(0).screenY)
      }
      def extrema(values: Seq[SInt]): (SInt, SInt) = {
        val Seq(a, b, c) = values
        val ab = a <= b; val ac = a <= c; val bc = b <= c
        (Mux(ab && ac, a, Mux(bc, b, c)), Mux(!ab && !ac, a, Mux(!bc, b, c)))
      }
      val (minX, maxX) = extrema(xs); val (minY, maxY) = extrema(ys)
      val width = ScreenLimit(settings.screenW, g.screenWidth);
      val height = ScreenLimit(settings.screenH, g.screenHeight)
      val lowX = Mux(settings.scissorEnable, settings.scissorMinX, 0.U);
      val lowY = Mux(settings.scissorEnable, settings.scissorMinY, 0.U)
      val highX = Mux(settings.scissorEnable && settings.scissorMaxX < width, settings.scissorMaxX, width)
      val highY = Mux(settings.scissorEnable && settings.scissorMaxY < height, settings.scissorMaxY, height)
      boundsMargin := Mux(
        triangle,
        0.U,
        Fp32RasterState.fixedSize(Mux(primitive.kind === 0.U, selectedPointSize, settings.lineWidth), g.subPixelBits)
      )
      boundsMin := VecInit(Seq(minX, minY)); boundsMax := VecInit(Seq(maxX, maxY))
      boundsLimits := VecInit(Seq(lowX, highX, lowY, highY).map(v => (v << g.subPixelBits).zext.pad(65)))
      boundsEmpty := lowX >= highX || lowY >= highY
      boundsNarrowed := (xs ++ ys).map(v => v === v(31, 0).asSInt.pad(64)).reduce(_ && _)
      phase := State.boundsCarries
    }
    is(State.boundsCarries) {
      for (k <- boundsA.indices) {
        boundsGenerate(k) := VecInit((0 until 4).map { i =>
          (boundsA(k)(i * 16 + 15, i * 16) +& boundsAddends(k)(i * 16 + 15, i * 16))(16)
        }).asUInt
        boundsPropagate(k) := VecInit((0 until 4).map { i =>
          (boundsA(k)(i * 16 + 15, i * 16) ^ boundsAddends(k)(i * 16 + 15, i * 16)).andR
        }).asUInt
      }
      phase := State.boundsExpand
    }
    is(State.boundsExpand) { expandedBounds := VecInit(nextBounds); phase := State.boundsCheck }
    is(State.boundsCheck) {
      val outside = boundsEmpty || expandedBounds(0) <= boundsLimits(0) || expandedBounds(1) >= boundsLimits(1) ||
        expandedBounds(2) <= boundsLimits(2) || expandedBounds(3) >= boundsLimits(3)
      // Triangle setup retains its signed-32 span restriction. Point/line
      // coverage has signed-33 deltas and checks squared length/weights before
      // narrowing, so representable endpoints may legitimately cross this span.
      val safeSpan = !triangle || !(expandedBounds(4)(64, 31).orR || expandedBounds(5)(64, 31).orR)
      when(stop) { phase := State.finish }
        .elsewhen(outside) { empty := true.B; phase := State.finish }
        .elsewhen(!boundsNarrowed || !safeSpan) { status := 7.U; phase := State.finish }
        .otherwise { phase := Mux(triangle && descriptor.depthOffset.enabled, State.offsetOffer, State.launch) }
    }
    is(State.offsetOffer) { when(offset.io.in.fire) { phase := State.offsetWait } }
    is(State.offsetWait) {
      when(offset.io.out.fire) {
        val r = offset.io.out.bits
        operations := operations + r.arithmeticOperations; arithmeticFlags := arithmeticFlags | r.arithmeticStatus;
        packingFlags := packingFlags | r.packingStatus
        when(r.status =/= 0.U && status === 0.U && !io.cancel) { status := r.status; fault := true.B }
        depthOffset := r.offset; phase := Mux(stop || r.status =/= 0.U, State.finish, State.launch)
      }
    }
    is(State.launch) {
      when(raster.io.draw.fire || small.map(_.io.in.fire).getOrElse(false.B)) { launched := true.B; phase := State.run }
    }
    is(State.run) {
      when(rasterReady && !interpolation.io.busy && !planes.map(_.io.busy).getOrElse(false.B)) { phase := State.finish }
    }
    is(State.finish) {
      result.identity := primitive.identity; result.sequence := primitive.sequence;
      result.primitiveId := primitive.primitiveId; result.instanceId := primitive.instanceId
      result.partIndex := descriptor.primitive.clipped.partIndex;
      result.status := Mux(io.cancel && status === 0.U, 4.U, status)
      result.launched := launched; result.culled := status === 0.U && !io.cancel && exported === 0.U;
      result.emptyBounds := empty
      result.rasterQuads := raw; result.discardedQuads := discarded; result.outputQuads := exported;
      result.coveredLanes := covered; result.helperLanes := helpers; result.coveredSamples := samples
      result.arithmeticOperations := operations; result.arithmeticStatus := arithmeticFlags;
      result.packingStatus := packingFlags
      result.interpolationFault := fault; result.faultX := faultX; result.faultY := faultY;
      result.faultLane := faultLane; phase := State.complete
    }
    is(State.complete) { when(io.completion.fire) { phase := State.idle } }
  }
  when(active && io.cancel && status === 0.U) { status := 4.U }
  when(phase === State.finish || phase === State.complete) {
    assert(
      rasterReady && !planes
        .map(_.io.busy)
        .getOrElse(
          false.B
        ) && !interpolation.io.busy && !coordinates.io.deq.valid && !offset.io.busy && !arithmetic.io.busy,
      "primitive completion escaped raster/interpolation/offset drain"
    )
  }
  when(offsetService) { assert(!interpolation.io.busy, "polygon setup overlapped live interpolation") }
  io.completion.valid := phase === State.complete; io.completion.bits := result
}
