package opengpu.core.memory

import chisel3._
import chisel3.util._
import opengpu.config.{CachePolicy, GpuConfig}
import opengpu.util.CarrySaveEventCounter

class L2PerformanceCounters extends Bundle {
  val loadHits = UInt(64.W)
  val loadMisses = UInt(64.W)
  val mshrMerges = UInt(64.W)
  val storesAccepted = UInt(64.W)
  val storeBlockedCycles = UInt(64.W)
}

/** A slice cannot reuse a lower ID until its matching response has returned to that slice. */
private[memory] final class L2LowerIds(config: GpuConfig, maxOutstanding: Int) {
  val misses = 4
  val blocking = misses + config.l2StoreEntries
  require(maxOutstanding > blocking, "four load MSHRs, configured stores, and one blocking AMO ID are required")
  val uncachedBase = blocking + 1
  val uncachedCount = math.min(2, maxOutstanding - uncachedBase)
  val perBank = uncachedBase + uncachedCount

  def directoryEntries(banks: Int): Int = math.min(maxOutstanding.toLong, perBank.toLong * banks).toInt
}

/** Shared L2 cache at the point where all compute-unit traffic has already been assigned a globally unique transaction
  * ID.
  *
  * Cacheable load misses use a four-entry non-blocking MSHR engine. Same-line requests merge, independent lines may
  * refill out of order, and each MSHR reserves its physical victim slot. Stores remain write-through and AMOs remain
  * serialized; both wait for load MSHRs to retire so a stale refill cannot overwrite a newer write. Tag and data arrays
  * use synchronous reads so emitted RTL can map to SRAM macros.
  */
class SharedL2Slice(
    config: GpuConfig = GpuConfig(),
    sets: Int = 128,
    ways: Int = 4,
    lineBytes: Int = 64,
    maxOutstanding: Int = 8,
    numComputeUnits: Int = 2,
    transactionsPerCu: Int = 4,
    useSramBlackBoxes: Boolean = false,
    bankIndex: Int = 0,
    bankCount: Int = 1
) extends Module {
  require(isPow2(sets) && sets > 1)
  require(isPow2(ways) && ways > 0)
  require(isPow2(lineBytes) && lineBytes == 64)
  require(maxOutstanding > 0)
  require(numComputeUnits > 0)
  require(isPow2(bankCount) && bankIndex >= 0 && bankIndex < bankCount)
  require(maxOutstanding >= numComputeUnits * transactionsPerCu)
  private val lowerIds = new L2LowerIds(config, maxOutstanding)

  private val offsetWidth = log2Ceil(lineBytes)
  private val indexWidth = log2Ceil(sets)
  private val tagWidth = config.xLen - offsetWidth - indexWidth
  private val wayWidth = math.max(1, log2Ceil(ways))
  private val lineWidth = lineBytes * 8

  val io = IO(new Bundle {
    val request = Flipped(Decoupled(new ComputeMemoryRequest(config, lineBytes, maxOutstanding)))
    val response = Decoupled(new ComputeMemoryResponse(lineBytes, maxOutstanding))
    val memoryRequest = Decoupled(new ComputeMemoryRequest(config, lineBytes, maxOutstanding))
    val memoryResponse = Flipped(Decoupled(new ComputeMemoryResponse(lineBytes, maxOutstanding)))
    val invalidate = Vec(numComputeUnits, Decoupled(new CacheLineInvalidate(config)))
    val invalidateDone = Vec(numComputeUnits, Flipped(Decoupled(new CacheLineInvalidate(config))))
    val atomicRequest = Vec(numComputeUnits, Flipped(Decoupled(new SharedAtomicRequest(config))))
    val atomicResponse = Vec(numComputeUnits, Decoupled(new SharedAtomicResponse(config)))
    val clearPerformanceCounters = Input(Bool())
    val performance = Output(new L2PerformanceCounters)

    /** Host-driven line invalidate: drop a resident line and snoop its L1 holders. It carries no data and issues no
      * lower-memory traffic, so the driver can make CPU-written memory visible to later GPU reads without a full cache
      * flush.
      */
    val hostInvalidate = Flipped(Decoupled(new L2HostInvalidate(config)))
    val hostInvalidateDone = Decoupled(new L2HostInvalidate(config))

    /** No unfinished transaction in this slice: FSM idle, no miss in flight, no store pending or awaiting
      * acknowledgement, no client response awaiting consumption.
      */
    val drained = Output(Bool())
  })

  private object State extends ChiselEnum {
    val idle, lookup, missAllocate, invalidate, storeAllocate, lower, respond, atomicRead, atomicExtract, atomicExecute,
        atomicWrite, atomicRespond, hostRespond, rangeRead, rangeCheck, rangeRespond = Value
  }
  private val state = RegInit(State.idle)
  private val request = Reg(new ComputeMemoryRequest(config, lineBytes, maxOutstanding))
  private val response = Reg(new ComputeMemoryResponse(lineBytes, maxOutstanding))
  private val responseWaiters = RegInit(0.U(maxOutstanding.W))
  private val waiterSharers = RegInit(0.U(numComputeUnits.W))
  private val lookupHit = RegInit(false.B)
  private val lookupHitWay = Reg(UInt(wayWidth.W))
  private val lookupHitData = Reg(UInt(lineWidth.W))
  private val lookupVictimWay = Reg(UInt(wayWidth.W))
  private val invalidateTargets = RegInit(0.U(numComputeUnits.W))
  private val invalidateSent = RegInit(0.U(numComputeUnits.W))
  private val invalidateAcked = RegInit(0.U(numComputeUnits.W))
  private val invalidateAddress = Reg(UInt(config.xLen.W))
  private val invalidateForReplacement = RegInit(false.B)
  private val atomicMode = RegInit(false.B)
  private val atomicOwner = Reg(UInt(math.max(1, log2Ceil(numComputeUnits)).W))
  private val atomicRequest = Reg(new SharedAtomicRequest(config))
  private val atomicLineData = Reg(UInt(lineWidth.W))
  private val atomicOldValue = Reg(UInt(32.W))
  private val atomicNewValue = Reg(UInt(32.W))
  private val atomicFault = RegInit(false.B)
  private val atomicTargetWay = Reg(UInt(wayWidth.W))
  private val lowerIssued = RegInit(false.B)
  private val invalidateForMiss = RegInit(false.B)
  // Host-driven line invalidate.  `hostInvMode` rides the normal lookup
  // machinery (like `atomicMode`); on a hit it drops the resident line and
  // snoops its L1 holders, on a miss it completes immediately.
  private val hostInvMode = RegInit(false.B)
  private val hostInvAddress = Reg(UInt(config.xLen.W))
  private val invalidateForHostInv = RegInit(false.B)
  private val rangeActive = RegInit(false.B)
  private val rangeEnd = Reg(UInt((config.xLen + 1).W))
  private val rangeSet = Reg(UInt(indexWidth.W))
  private val rangeWay = Reg(UInt(wayWidth.W))
  private val invalidateForRange = RegInit(false.B)
  private val missEntry = Reg(UInt(2.W))
  private val missVictimWay = Reg(UInt(wayWidth.W))
  private val missVictimRotated = RegInit(false.B)
  private val allocatedVictimValid = Reg(Bool())
  private val allocatedVictimSharers = Reg(UInt(numComputeUnits.W))
  private val allocatedVictimAddress = Reg(UInt(config.xLen.W))

  // Registered fill stage.  The MSHR fill handshake is captured one cycle
  // before the tag/data/valid update so the miss-table selection cone
  // (candidate priority encode plus the dynamic entry mux over the 512-bit
  // refill data) does not drive the single-port SRAM access pins
  // combinationally - that cone was the block's core critical path
  // (missEngine.table.valid -> data SRAM write data).
  private val fillWriteValid = RegInit(false.B)
  private val fillWriteSet = Reg(UInt(indexWidth.W))
  private val fillWriteWay = Reg(UInt(wayWidth.W))
  private val fillWriteTag = Reg(UInt(tagWidth.W))
  private val fillWriteData = Reg(UInt(lineWidth.W))
  private val fillWriteSharers = Reg(UInt(numComputeUnits.W))
  private val fillWriteSharerUpdate = Reg(Bool())
  private val fillWriteFault = Reg(Bool())

  // The registered fill commits to the single-port arrays in one cycle.
  // That write suppresses any synchronous lookup read launched in the same
  // cycle (write priority), so the tags visible in the following cycle are
  // stale; hold the lookup decision for one bubble cycle while a fresh read
  // is relaunched.  The commit cycle itself still evaluates a consistent
  // pre-fill snapshot, and same-line requests merge in the MSHR because the
  // filling entry is still valid then.
  private val fillWriteCommit = fillWriteValid && !fillWriteFault
  private val sharerUpdateCommit = fillWriteCommit && fillWriteSharerUpdate
  private val fillCommitBubble = RegNext(fillWriteCommit, false.B)

  private val tags = Seq.fill(ways)(Module(new L2SramArray(sets, tagWidth, useSramBlackBoxes)))
  private val data = Seq.fill(ways)(Module(new L2SramArray(sets, lineWidth, useSramBlackBoxes)))
  // Pack one valid bit per set into a bitmap per way.  The Vec[Bool]
  // representation elaborates into one scalar state element and dynamic
  // enable chain per set; a packed bitmap keeps the same indexed semantics
  // while presenting the simulator with four compact values.
  private val valid = Seq.fill(ways)(RegInit(0.U(sets.W)))
  // A negative fingerprint proves a directory miss without reading the
  // synchronous tag/data SRAM. Collisions retain the ordinary coherent path.
  private val directoryFingerprints = Seq.fill(ways)(Mem(sets, UInt(6.W)))
  private def fingerprint(tag: UInt): UInt =
    (0 until tagWidth by 6).map(lo => tag(math.min(tagWidth - 1, lo + 5), lo).pad(6)).reduce(_ ^ _)
  private val nextVictim =
    RegInit(VecInit(Seq.fill(sets)(0.U(wayWidth.W))))
  // Keep sharer state as indexed memories so CIRCT can preserve the
  // set-indexed update instead of expanding every set into a scalar enable
  // ladder. Valid bits remain packed because they are consumed as a bitmap.
  // Sharer contents need no reset writes: every consumer first proves the
  // corresponding line valid, and valid bits reset to zero.
  private val sharers = Seq.fill(ways)(Mem(sets, UInt(numComputeUnits.W)))
  private val missEngine = Module(
    new L2MissEngine(
      config,
      entries = lowerIds.misses,
      maxOutstanding = maxOutstanding,
      numComputeUnits = numComputeUnits,
      lineBytes = lineBytes,
      sets = sets,
      ways = ways
    )
  )
  private val storeTable = Module(
    new L2StoreTransactionTable(
      config,
      entries = config.l2StoreEntries,
      lineBytes = lineBytes,
      maxOutstanding = maxOutstanding,
      lowerIdBase = lowerIds.misses
    )
  )
  // Separate lower IDs let an independent uncached reader proceed behind a
  // stalled one. Small configurations retain the existing capacity and fallback.
  private val uncachedReads = Seq.tabulate(lowerIds.uncachedCount) { i =>
    Module(new L2UncachedRead(config, maxOutstanding, lowerId = lowerIds.uncachedBase + i))
  }
  private val uncachedIdle = !uncachedReads.map(_.io.active).foldLeft(false.B)(_ || _)
  private val loadHitCounter = Module(new CarrySaveEventCounter())
  private val loadMissCounter = Module(new CarrySaveEventCounter())
  private val mshrMergeCounter = Module(new CarrySaveEventCounter())
  private val storeAcceptedCounter = Module(new CarrySaveEventCounter())
  private val storeBlockedCounter = Module(new CarrySaveEventCounter())
  private val performanceCounters =
    Seq(loadHitCounter, loadMissCounter, mshrMergeCounter, storeAcceptedCounter, storeBlockedCounter)
  performanceCounters.foreach(_.io.clear := io.clearPerformanceCounters)
  io.performance.loadHits := loadHitCounter.io.value
  io.performance.loadMisses := loadMissCounter.io.value
  io.performance.mshrMerges := mshrMergeCounter.io.value
  io.performance.storesAccepted := storeAcceptedCounter.io.value
  io.performance.storeBlockedCycles := storeBlockedCounter.io.value

  private val atomicArbiter = Module(new RRArbiter(new SharedAtomicRequest(config), numComputeUnits))
  for (cu <- 0 until numComputeUnits) {
    atomicArbiter.io.in(cu) <> io.atomicRequest(cu)
  }
  private val loadMissesActive = missEngine.io.validEntries.orR
  // The characterized ASAP7 SRAM is single-ported. A returning miss may
  // write any way, so do not launch another synchronous lookup that cycle.
  private val missResponsePresented = io.memoryResponse.valid &&
    io.memoryResponse.bits.transactionId < lowerIds.misses.U
  private val acceptAtomic = state === State.idle && !loadMissesActive &&
    !storeTable.io.active && uncachedIdle && !missResponsePresented &&
    atomicArbiter.io.out.valid
  atomicArbiter.io.out.ready := state === State.idle && !loadMissesActive &&
    !storeTable.io.active && uncachedIdle && !missResponsePresented
  // Host invalidate traffic is low priority: it only enters the lookup path
  // when no normal request or atomic is waiting.
  private val rangeWellFormed = !io.hostInvalidate.bits.lineAddress(offsetWidth - 1, 0).orR &&
    !io.hostInvalidate.bits.endExclusive(offsetWidth - 1, 0).orR &&
    io.hostInvalidate.bits.endExclusive > io.hostInvalidate.bits.lineAddress &&
    io.hostInvalidate.bits.endExclusive <= (BigInt(1) << config.xLen).U
  private val acceptHostInv = state === State.idle && !loadMissesActive &&
    !storeTable.io.active && uncachedIdle && !missResponsePresented &&
    !atomicArbiter.io.out.valid && !io.request.valid && io.hostInvalidate.valid &&
    (!io.hostInvalidate.bits.isRange ||
      (rangeWellFormed && !fillWriteValid && !fillCommitBubble))
  io.hostInvalidate.ready := acceptHostInv
  when(io.hostInvalidate.valid && io.hostInvalidate.bits.isRange) {
    assert(rangeWellFormed, "host range must carry aligned full-width physical bounds")
  }
  private val lookupAddress = Mux(
    acceptHostInv,
    io.hostInvalidate.bits.lineAddress,
    Mux(acceptAtomic, atomicArbiter.io.out.bits.address, io.request.bits.address)
  )
  private val incomingTagForFilter = io.request.bits.address(config.xLen - 1, offsetWidth + indexWidth)
  private val incomingSetForFilter = io.request.bits.address(offsetWidth + indexWidth - 1, offsetWidth)
  private val possibleDirectoryHit = (0 until ways)
    .map(way =>
      valid(way)(incomingSetForFilter) &&
        directoryFingerprints(way)(incomingSetForFilter) === fingerprint(incomingTagForFilter)
    )
    .reduce(_ || _)
  private val incomingFullLine = io.request.bits.sizeLog2 === offsetWidth.U &&
    io.request.bits.address(offsetWidth - 1, 0) === 0.U
  private val bypassLookup = !incomingFullLine ||
    (!io.request.bits.isWrite && !CachePolicy.isCacheable(io.request.bits.cachePolicy)) ||
    (io.request.bits.isWrite && !possibleDirectoryHit && !fillWriteValid)
  private val lookupFire = (acceptHostInv && !io.hostInvalidate.bits.isRange) || atomicArbiter.io.out.fire ||
    (io.request.fire && state === State.idle && !bypassLookup)
  private val incomingIndex =
    lookupAddress(offsetWidth + indexWidth - 1, offsetWidth)
  private val requestIndex =
    request.address(offsetWidth + indexWidth - 1, offsetWidth)
  // The old tag must stop serving hits as soon as its way is reserved.
  // Otherwise a reader can reinstall that line after the eviction probes,
  // then lose its directory sharer when the replacement fill overwrites it.
  private val retiringVictim = state === State.missAllocate &&
    missEngine.io.allocation.valid && !missEngine.io.allocation.bits.merged
  private val validAfterRetirement = VecInit((0 until ways).map { way =>
    Mux(retiringVictim && lookupVictimWay === way.U, valid(way).bitSet(requestIndex, false.B), valid(way))
  })
  for (way <- 0 until ways) {
    when(retiringVictim && lookupVictimWay === way.U) {
      valid(way) := validAfterRetirement(way)
    }
  }
  private val lookupReadIndex = Mux(lookupFire, incomingIndex, requestIndex)
  private val lookupReadEnable = lookupFire || state === State.lookup
  for (way <- 0 until ways) {
    tags(way).io.readEnable := lookupReadEnable || state === State.rangeRead
    tags(way).io.readAddress := Mux(state === State.rangeRead, rangeSet, lookupReadIndex)
    tags(way).io.writeEnable := false.B
    tags(way).io.writeAddress := 0.U
    tags(way).io.writeData := 0.U
    data(way).io.readEnable := lookupReadEnable
    data(way).io.readAddress := lookupReadIndex
    data(way).io.writeEnable := false.B
    data(way).io.writeAddress := 0.U
    data(way).io.writeData := 0.U
  }
  private val tagRead = VecInit(tags.map(_.io.readData))
  private val dataRead = VecInit(data.map(_.io.readData))

  private val requestTag =
    request.address(config.xLen - 1, offsetWidth + indexWidth)
  private val cacheable = request.sizeLog2 === offsetWidth.U &&
    request.address(offsetWidth - 1, 0) === 0.U
  // An uncached page bypasses the L2 on reads: no hit, no allocation.  Lower
  // memory is authoritative because stores are write-through and a
  // non-coherent writer (the CPU) writes there too.
  private val cacheableRead = cacheable &&
    CachePolicy.isCacheable(request.cachePolicy)
  private val hitByWay = VecInit((0 until ways).map { way =>
    valid(way)(requestIndex) && tagRead(way) === requestTag
  })
  private val hit = hitByWay.asUInt.orR
  private val hitWay = PriorityEncoder(hitByWay)
  private val hitData = Mux1H(hitByWay, dataRead)
  private val invalidByWay = VecInit((0 until ways).map { way =>
    !valid(way)(requestIndex)
  })
  private val hasInvalid = invalidByWay.asUInt.orR
  private val victimWay = Mux(hasInvalid, PriorityEncoder(invalidByWay), nextVictim(requestIndex))
  private def followingWay(way: UInt): UInt =
    if (ways == 1) 0.U else (way + 1.U)(wayWidth - 1, 0)

  private val requesterCu =
    request.transactionId / transactionsPerCu.U
  private val requesterOH = UIntToOH(requesterCu, numComputeUnits)
  private val hitSharers = Mux1H(hitByWay, VecInit(sharers.map(_(requestIndex))))
  // Only a private-cache writer can exclude its own L1 from the probes.
  // Host/DMA IDs are outside the CU range; UIntToOH truncation can alias
  // those IDs to a real CU (e.g. staging ID 34 / 4 aliases CU0 in a 5-client
  // directory), silently leaving that CU's old copy valid.
  private val otherSharers = hitSharers & ~Mux(request.cacheClient, requesterOH, 0.U)
  private val victimSharers = Mux1H(UIntToOH(victimWay, ways), VecInit(sharers.map(_(requestIndex))))
  private val victimTag = Mux1H(UIntToOH(victimWay, ways), tagRead)
  private val victimValid = Mux1H(UIntToOH(victimWay, ways), VecInit(valid.map(_(requestIndex))))
  private val victimAddress = Cat(victimTag, requestIndex, 0.U(offsetWidth.W))
  private val selectedMissWay = Mux(missVictimRotated, missVictimWay, victimWay)
  private val selectedMissSharers = Mux1H(UIntToOH(selectedMissWay, ways), VecInit(sharers.map(_(requestIndex))))
  private val selectedMissTag = Mux1H(UIntToOH(selectedMissWay, ways), tagRead)
  private val selectedMissValid = Mux1H(UIntToOH(selectedMissWay, ways), VecInit(valid.map(_(requestIndex))))
  private val selectedMissAddress = Cat(selectedMissTag, requestIndex, 0.U(offsetWidth.W))
  private val activeLine = Cat(request.address(config.xLen - 1, offsetWidth), 0.U(offsetWidth.W))

  private val atomicLineAddress = Cat(atomicRequest.address(config.xLen - 1, offsetWidth), 0.U(offsetWidth.W))
  private val atomicCacheable = CachePolicy.isCacheable(atomicRequest.cachePolicy)
  private val atomicWordShift = Cat(atomicRequest.address(offsetWidth - 1, 2), 0.U(5.W))
  private val atomicReadWord = (atomicLineData >> atomicWordShift)(31, 0)
  private val atomicResult = MuxLookup(
    atomicRequest.operation,
    atomicRequest.operand
  )(
    Seq(
      AtomicMemoryOp.compareSwap -> Mux(
        atomicOldValue === atomicRequest.compareValue,
        atomicRequest.operand,
        atomicOldValue
      ),
      AtomicMemoryOp.swap -> atomicRequest.operand,
      AtomicMemoryOp.add -> (atomicOldValue + atomicRequest.operand),
      AtomicMemoryOp.xor -> (atomicOldValue ^ atomicRequest.operand),
      AtomicMemoryOp.or -> (atomicOldValue | atomicRequest.operand),
      AtomicMemoryOp.and -> (atomicOldValue & atomicRequest.operand),
      AtomicMemoryOp.min -> Mux(
        atomicOldValue.asSInt < atomicRequest.operand.asSInt,
        atomicOldValue,
        atomicRequest.operand
      ),
      AtomicMemoryOp.max -> Mux(
        atomicOldValue.asSInt > atomicRequest.operand.asSInt,
        atomicOldValue,
        atomicRequest.operand
      ),
      AtomicMemoryOp.minu -> Mux(atomicOldValue < atomicRequest.operand, atomicOldValue, atomicRequest.operand),
      AtomicMemoryOp.maxu -> Mux(atomicOldValue > atomicRequest.operand, atomicOldValue, atomicRequest.operand)
    )
  )
  private val atomicWordMask = ("hf".U(lineBytes.W) << atomicRequest.address(offsetWidth - 1, 0))
  private val atomicWriteData = atomicNewValue <<
    (atomicRequest.address(offsetWidth - 1, 0) << 3)
  private val atomicMergedBytes = Wire(Vec(lineBytes, UInt(8.W)))
  private val atomicOldBytes = atomicLineData.asTypeOf(Vec(lineBytes, UInt(8.W)))
  private val atomicByteOffset = atomicRequest.address(offsetWidth - 1, 0)
  // The final word ends at byte 64; retain that carry in the cached-line merge.
  private val atomicByteEnd = atomicByteOffset +& 4.U
  for (byte <- 0 until lineBytes) {
    val relative = byte.U - atomicByteOffset
    val replace = byte.U >= atomicByteOffset && byte.U < atomicByteEnd
    atomicMergedBytes(byte) := Mux(replace, (atomicNewValue >> (relative << 3))(7, 0), atomicOldBytes(byte))
  }
  private val atomicMergedLine = atomicMergedBytes.asUInt

  private val mergedBytes = Wire(Vec(lineBytes, UInt(8.W)))
  private val oldBytes = lookupHitData.asTypeOf(Vec(lineBytes, UInt(8.W)))
  private val writeBytes = request.writeData.asTypeOf(Vec(lineBytes, UInt(8.W)))
  for (byte <- 0 until lineBytes) {
    mergedBytes(byte) := Mux(request.byteMask(byte), writeBytes(byte), oldBytes(byte))
  }

  private val incomingLine = Cat(io.request.bits.address(config.xLen - 1, offsetWidth), 0.U(offsetWidth.W))
  private val mergeLoad = state === State.lower && !request.isWrite &&
    request.sizeLog2 === offsetWidth.U && !io.request.bits.isWrite &&
    io.request.bits.sizeLog2 === offsetWidth.U && incomingLine === activeLine &&
    (CachePolicy.isCacheable(io.request.bits.cachePolicy) === CachePolicy.isCacheable(request.cachePolicy)) &&
    !responseWaiters(io.request.bits.transactionId)
  private val incomingRequesterCu =
    io.request.bits.transactionId / transactionsPerCu.U
  private val incomingRequesterOH = UIntToOH(incomingRequesterCu, numComputeUnits)
  storeTable.io.queryAddress := io.request.bits.address
  private val incomingUncachedRead = !io.request.bits.isWrite &&
    (!incomingFullLine || !CachePolicy.isCacheable(io.request.bits.cachePolicy))
  uncachedReads.foreach(_.io.queryAddress := io.request.bits.address)
  private val uncachedAvailable = uncachedReads.map(_.io.allocate.ready).foldLeft(false.B)(_ || _)
  private val uncachedConflict = uncachedReads.map(_.io.queryConflict).foldLeft(false.B)(_ || _)
  private val uncachedAdmission = if (uncachedReads.nonEmpty) {
    (!incomingUncachedRead || uncachedAvailable) && (!io.request.bits.isWrite || !uncachedConflict)
  } else true.B
  io.request.ready := (state === State.idle && !atomicArbiter.io.out.valid &&
    uncachedAdmission && !missResponsePresented &&
    (!io.request.bits.isWrite || !loadMissesActive) &&
    (!storeTable.io.queryConflict || io.request.bits.isWrite)) ||
    mergeLoad
  private val regularResponse = Wire(Decoupled(new ComputeMemoryResponse(lineBytes, maxOutstanding)))
  regularResponse.valid := state === State.respond
  regularResponse.bits := response
  regularResponse.bits.transactionId := L2PriorityEncoder(responseWaiters)
  private val responseArbiter = Module(
    new RRArbiter(new ComputeMemoryResponse(lineBytes, maxOutstanding), 3 + uncachedReads.size)
  )
  responseArbiter.io.in(0) <> regularResponse
  responseArbiter.io.in(1).valid := missEngine.io.response.valid
  responseArbiter.io.in(1).bits.readData := missEngine.io.response.bits.readData
  responseArbiter.io.in(1).bits.transactionId :=
    missEngine.io.response.bits.transactionId
  responseArbiter.io.in(1).bits.fault := missEngine.io.response.bits.fault
  missEngine.io.response.ready := responseArbiter.io.in(1).ready
  responseArbiter.io.in(2) <> storeTable.io.response
  uncachedReads.zipWithIndex.foreach { case (slot, i) => responseArbiter.io.in(3 + i) <> slot.io.response }
  io.response <> responseArbiter.io.out

  // Fully drained for completion purposes: the FSM is idle, no miss fill is
  // in flight, no captured fill is still waiting for its SRAM write, and no
  // store transaction is pending or awaiting its acknowledgement (a freed
  // store-table entry means its lower-memory write was acknowledged).
  // Store visibility - what a completion fence needs - does not depend on
  // the responseWaiters presentation accounting, whose bits are cleared by
  // the regular response path.
  io.drained := state === State.idle && !loadMissesActive &&
    !storeTable.io.active && uncachedIdle && !fillWriteValid && !hostInvMode &&
    !rangeActive && !fillCommitBubble && !io.hostInvalidate.valid

  private val blockingMemoryRequest = Wire(Decoupled(new ComputeMemoryRequest(config, lineBytes, maxOutstanding)))
  blockingMemoryRequest.valid := (state === State.lower ||
    state === State.atomicRead || state === State.atomicWrite) && !lowerIssued
  blockingMemoryRequest.bits := request
  blockingMemoryRequest.bits.transactionId := lowerIds.blocking.U
  when(state === State.atomicRead) {
    blockingMemoryRequest.bits.address := atomicLineAddress
    blockingMemoryRequest.bits.writeData := 0.U
    blockingMemoryRequest.bits.byteMask := 0.U
    blockingMemoryRequest.bits.isWrite := false.B
    blockingMemoryRequest.bits.sizeLog2 := offsetWidth.U
    blockingMemoryRequest.bits.cacheClient := false.B
    blockingMemoryRequest.bits.cacheResident := false.B
  }
  when(state === State.atomicWrite) {
    blockingMemoryRequest.bits.address := atomicLineAddress
    blockingMemoryRequest.bits.writeData := atomicWriteData
    blockingMemoryRequest.bits.byteMask := atomicWordMask
    blockingMemoryRequest.bits.isWrite := true.B
    blockingMemoryRequest.bits.sizeLog2 := offsetWidth.U
    blockingMemoryRequest.bits.cacheClient := false.B
    blockingMemoryRequest.bits.cacheResident := false.B
  }
  private val memoryRequestArbiter = Module(
    new RRArbiter(new ComputeMemoryRequest(config, lineBytes, maxOutstanding), 3 + uncachedReads.size)
  )
  memoryRequestArbiter.io.in(0) <> blockingMemoryRequest
  memoryRequestArbiter.io.in(1) <> storeTable.io.lowerRequest
  memoryRequestArbiter.io.in(2) <> missEngine.io.lowerRequest
  uncachedReads.zipWithIndex.foreach { case (slot, i) => memoryRequestArbiter.io.in(3 + i) <> slot.io.lowerRequest }
  io.memoryRequest <> memoryRequestArbiter.io.out
  when(blockingMemoryRequest.fire) { lowerIssued := true.B }

  private val responseIsMiss = io.memoryResponse.bits.transactionId < lowerIds.misses.U
  private val responseIsStore = io.memoryResponse.bits.transactionId >= lowerIds.misses.U &&
    io.memoryResponse.bits.transactionId < lowerIds.blocking.U
  missEngine.io.lowerResponse.valid := io.memoryResponse.valid && responseIsMiss
  missEngine.io.lowerResponse.bits := io.memoryResponse.bits
  storeTable.io.lowerResponse.valid :=
    io.memoryResponse.valid && responseIsStore
  storeTable.io.lowerResponse.bits := io.memoryResponse.bits
  private val uncachedResponseMatches =
    uncachedReads.indices.map(i => io.memoryResponse.bits.transactionId === (lowerIds.uncachedBase + i).U)
  private val responseIsUncached = uncachedResponseMatches.foldLeft(false.B)(_ || _)
  uncachedReads.zipWithIndex.foreach { case (slot, i) =>
    slot.io.lowerResponse.valid := io.memoryResponse.valid && uncachedResponseMatches(i)
    slot.io.lowerResponse.bits := io.memoryResponse.bits
    val earlierAvailable = uncachedReads.take(i).map(_.io.allocate.ready).foldLeft(false.B)(_ || _)
    slot.io.allocate.valid := io.request.fire && state === State.idle && incomingUncachedRead && !earlierAvailable
    slot.io.allocate.bits := io.request.bits
  }
  private val uncachedResponseReady = uncachedReads
    .zip(uncachedResponseMatches)
    .map { case (slot, matches) => matches && slot.io.lowerResponse.ready }
    .foldLeft(false.B)(_ || _)
  private val blockingMemoryResponseReady = state === State.lower ||
    state === State.atomicRead || state === State.atomicWrite
  io.memoryResponse.ready := Mux(
    responseIsMiss,
    missEngine.io.lowerResponse.ready,
    Mux(
      responseIsStore,
      storeTable.io.lowerResponse.ready,
      Mux(responseIsUncached, uncachedResponseReady, blockingMemoryResponseReady)
    )
  )
  private val blockingMemoryResponseFire = io.memoryResponse.fire &&
    !responseIsMiss && !responseIsStore && !responseIsUncached
  when(io.memoryResponse.valid) {
    assert(
      responseIsMiss || responseIsStore || responseIsUncached ||
        io.memoryResponse.bits.transactionId === lowerIds.blocking.U,
      "L2 slice response must identify a load, store, or blocking transaction"
    )
  }
  storeTable.io.allocate.valid := state === State.storeAllocate
  storeTable.io.allocate.bits := request
  loadHitCounter.io.increment := state === State.lookup && !fillCommitBubble && !sharerUpdateCommit &&
    !atomicMode && !hostInvMode && cacheableRead && !request.isWrite && hit
  loadMissCounter.io.increment := missEngine.io.miss.fire
  mshrMergeCounter.io.increment := state === State.missAllocate &&
    missEngine.io.allocation.valid && missEngine.io.allocation.bits.merged
  storeAcceptedCounter.io.increment := storeTable.io.allocate.fire
  storeBlockedCounter.io.increment := state === State.storeAllocate &&
    !storeTable.io.allocate.ready
  // The bubble must suppress the handshake itself, not only the FSM's
  // reaction to it: a miss captured by the table while the slice is held
  // would never be authorized and would deadlock the entry.
  missEngine.io.miss.valid := state === State.lookup && !fillCommitBubble && !sharerUpdateCommit &&
    !atomicMode && !hostInvMode && cacheableRead && !request.isWrite && !hit
  missEngine.io.miss.bits.lineAddress := activeLine
  missEngine.io.miss.bits.transactionId := request.transactionId
  missEngine.io.miss.bits.requester := requesterCu
  missEngine.io.miss.bits.trackSharer := request.cacheClient
  missEngine.io.miss.bits.victimSet := requestIndex
  missEngine.io.miss.bits.victimWay := selectedMissWay
  missEngine.io.authorize.valid := false.B
  missEngine.io.authorize.bits := missEntry
  missEngine.io.fill.ready := true.B
  private val invalidateFire = Wire(Vec(numComputeUnits, Bool()))
  private val invalidateAckFire = Wire(Vec(numComputeUnits, Bool()))
  for (cu <- 0 until numComputeUnits) {
    io.invalidate(cu).valid := state === State.invalidate &&
      invalidateTargets(cu) && !invalidateSent(cu)
    io.invalidate(cu).bits.lineAddress := invalidateAddress
    invalidateFire(cu) := io.invalidate(cu).fire
    io.invalidateDone(cu).ready := state === State.invalidate &&
      invalidateTargets(cu) && invalidateSent(cu) && !invalidateAcked(cu)
    invalidateAckFire(cu) := io.invalidateDone(cu).fire
    when(io.invalidateDone(cu).fire) {
      assert(
        io.invalidateDone(cu).bits.lineAddress === invalidateAddress,
        "L1 invalidation acknowledgement must match the active L2 line"
      )
    }
    io.atomicResponse(cu).valid := state === State.atomicRespond &&
      atomicOwner === cu.U
    io.atomicResponse(cu).bits.warpId := atomicRequest.warpId
    io.atomicResponse(cu).bits.oldValue := atomicOldValue
    io.atomicResponse(cu).bits.fault := atomicFault
    io.atomicResponse(cu).bits.pageFault := false.B
  }

  when(io.request.fire) {
    when(state === State.idle) {
      missVictimRotated := false.B
      request := io.request.bits
      responseWaiters := UIntToOH(io.request.bits.transactionId, maxOutstanding)
      waiterSharers := Mux(io.request.bits.cacheClient, incomingRequesterOH, 0.U)
      atomicMode := false.B
      hostInvMode := false.B
      when(bypassLookup) {
        lookupHit := false.B
        state := Mux(
          io.request.bits.isWrite,
          State.storeAllocate,
          if (uncachedReads.nonEmpty) State.idle else State.lower
        )
      }.otherwise {
        state := State.lookup
      }
    }.otherwise {
      responseWaiters := responseWaiters | UIntToOH(io.request.bits.transactionId, maxOutstanding)
      when(io.request.bits.cacheClient) {
        waiterSharers := waiterSharers | incomingRequesterOH
      }
    }
  }
  when(atomicArbiter.io.out.fire) {
    atomicRequest := atomicArbiter.io.out.bits
    atomicOwner := atomicArbiter.io.chosen
    atomicMode := true.B
    hostInvMode := false.B
    atomicFault := false.B
    // Reuse the normal lookup address/index machinery without admitting this
    // request to the normal response path.
    request.address := atomicArbiter.io.out.bits.address
    request.transactionId := Cat(atomicArbiter.io.chosen, 0.U(math.max(1, log2Ceil(transactionsPerCu)).W))
    request.sizeLog2 := offsetWidth.U
    request.isWrite := false.B
    request.cacheClient := false.B
    request.cacheResident := false.B
    request.cachePolicy := atomicArbiter.io.out.bits.cachePolicy
    request.writeData := 0.U
    request.byteMask := 0.U
    state := State.lookup
  }
  when(acceptHostInv) {
    hostInvMode := !io.hostInvalidate.bits.isRange
    hostInvAddress := io.hostInvalidate.bits.lineAddress
    rangeActive := io.hostInvalidate.bits.isRange
    rangeEnd := io.hostInvalidate.bits.endExclusive
    rangeSet := 0.U
    rangeWay := 0.U
    invalidateForRange := false.B
    // Reuse the lookup index/tag machinery; this request returns no data and
    // issues no lower-memory traffic.
    request.address := io.hostInvalidate.bits.lineAddress
    request.transactionId := 0.U
    request.sizeLog2 := offsetWidth.U
    request.isWrite := false.B
    request.cacheClient := false.B
    request.cacheResident := false.B
    request.cachePolicy := CachePolicy.cached
    request.writeData := 0.U
    request.byteMask := 0.U
    state := Mux(io.hostInvalidate.bits.isRange, State.rangeRead, State.lookup)
  }

  // Range ownership is exclusive after the banked coordinator drained all
  // accepted work. The real synchronous tags retain the complete physical
  // address, including the bits used by the wrapper's XOR bank selection.
  private def advanceRange(): Unit = {
    when(rangeWay === (ways - 1).U) {
      rangeWay := 0.U
      when(rangeSet === (sets - 1).U) {
        state := State.rangeRespond
      }.otherwise {
        rangeSet := rangeSet + 1.U
        state := State.rangeRead
      }
    }.otherwise {
      rangeWay := rangeWay + 1.U
      // An enabled synchronous SRAM read does not promise to retain its
      // output while disabled, including an arbitrarily long holder ACK.
      // Every way decision therefore has its own immediately preceding read.
      state := State.rangeRead
    }
  }
  private val rangeLine = Cat(tagRead(rangeWay), rangeSet, 0.U(offsetWidth.W))
  private val rangeValid = VecInit(valid.map(_(rangeSet)))(rangeWay)
  private val rangeHolders = VecInit(sharers.map(_(rangeSet)))(rangeWay)
  when(state === State.rangeRead) { state := State.rangeCheck }
  when(state === State.rangeCheck) {
    if (bankCount > 1) {
      val bits = log2Ceil(bankCount)
      val reconstructedBank = rangeLine(offsetWidth + indexWidth + bits - 1, offsetWidth + indexWidth) ^
        rangeLine(offsetWidth + bits - 1, offsetWidth)
      when(rangeValid) {
        assert(
          reconstructedBank === bankIndex.U,
          "range scan must reconstruct a physical address in its owning XOR bank"
        )
      }
    }
    when(rangeValid && rangeLine >= hostInvAddress && rangeLine.pad(config.xLen + 1) < rangeEnd) {
      for (way <- 0 until ways) {
        when(rangeWay === way.U) {
          valid(way) := validAfterRetirement(way).bitSet(rangeSet, false.B)
          sharers(way)(rangeSet) := 0.U
        }
      }
      when(rangeHolders.orR) {
        invalidateTargets := rangeHolders
        invalidateSent := 0.U
        invalidateAcked := 0.U
        invalidateAddress := rangeLine
        invalidateForRange := true.B
        state := State.invalidate
      }.otherwise { advanceRange() }
    }.otherwise { advanceRange() }
  }

  when(state === State.lookup && !fillCommitBubble && !sharerUpdateCommit) {
    lookupHit := hit
    lookupHitWay := hitWay
    lookupHitData := hitData
    lookupVictimWay := victimWay
    when(hostInvMode) {
      when(hit) {
        // Drop the resident line and its L1 copies.  Lower memory is
        // authoritative: stores are write-through, so the dropped line is
        // clean and any CPU write to it is already visible in lower memory.
        for (way <- 0 until ways) {
          when(hitWay === way.U) {
            valid(way) := validAfterRetirement(way).bitSet(requestIndex, false.B)
            sharers(way)(requestIndex) := 0.U
          }
        }
        when(hitSharers.orR) {
          invalidateTargets := hitSharers
          invalidateSent := 0.U
          invalidateAcked := 0.U
          invalidateAddress := hostInvAddress
          invalidateForReplacement := false.B
          invalidateForHostInv := true.B
          state := State.invalidate
        }.otherwise {
          state := State.hostRespond
        }
      }.otherwise {
        state := State.hostRespond
      }
    }.elsewhen(atomicMode) {
      when(atomicRequest.address(1, 0).orR) {
        atomicFault := true.B
        atomicOldValue := 0.U
        state := State.atomicRespond
      }.elsewhen(hit) {
        atomicTargetWay := hitWay
        atomicLineData := hitData
        // An uncached mapping must read authoritative lower memory, even if
        // another alias previously populated this physical line in L2/L1.
        when(!atomicCacheable) {
          for (way <- 0 until ways) {
            when(hitWay === way.U) {
              valid(way) := validAfterRetirement(way).bitSet(requestIndex, false.B)
              sharers(way)(requestIndex) := 0.U
            }
          }
        }
        when(hitSharers.orR) {
          invalidateTargets := hitSharers
          invalidateSent := 0.U
          invalidateAcked := 0.U
          invalidateAddress := atomicLineAddress
          invalidateForReplacement := false.B
          state := State.invalidate
        }.otherwise {
          state := Mux(atomicCacheable, State.atomicExtract, State.atomicRead)
        }
      }.elsewhen(atomicCacheable && victimValid && victimSharers.orR) {
        atomicTargetWay := victimWay
        invalidateTargets := victimSharers
        invalidateSent := 0.U
        invalidateAcked := 0.U
        invalidateAddress := victimAddress
        invalidateForReplacement := true.B
        state := State.invalidate
      }.otherwise {
        atomicTargetWay := victimWay
        state := State.atomicRead
      }
    }.elsewhen(cacheableRead && !request.isWrite && hit) {
      response.readData := hitData
      response.fault := false.B
      response.transactionId := request.transactionId
      nextVictim(requestIndex) := followingWay(hitWay)
      when(request.cacheClient) {
        for (way <- 0 until ways) {
          when(hitWay === way.U) {
            sharers(way)(requestIndex) := sharers(way)(requestIndex) | requesterOH
          }
        }
      }
      state := State.respond
    }.elsewhen(cacheable && request.isWrite && hit && otherSharers.orR) {
      invalidateTargets := otherSharers
      invalidateSent := 0.U
      invalidateAcked := 0.U
      invalidateAddress := request.address
      invalidateForReplacement := false.B
      state := State.invalidate
    }.elsewhen(cacheableRead && !request.isWrite && !hit) {
      when(missEngine.io.miss.fire) {
        lookupVictimWay := selectedMissWay
        allocatedVictimValid := selectedMissValid
        allocatedVictimSharers := selectedMissSharers
        allocatedVictimAddress := selectedMissAddress
        missVictimRotated := false.B
        state := State.missAllocate
      }.otherwise {
        missVictimWay := followingWay(selectedMissWay)
        missVictimRotated := true.B
      }
    }.elsewhen(request.isWrite) {
      state := State.storeAllocate
    }.otherwise {
      state := State.lower
    }
  }

  when(state === State.missAllocate && missEngine.io.allocation.valid) {
    when(missEngine.io.allocation.bits.merged) {
      state := State.idle
    }.otherwise {
      missEntry := missEngine.io.allocation.bits.entryId
      when(allocatedVictimValid && allocatedVictimSharers.orR) {
        invalidateTargets := allocatedVictimSharers
        invalidateSent := 0.U
        invalidateAcked := 0.U
        invalidateAddress := allocatedVictimAddress
        invalidateForReplacement := true.B
        invalidateForMiss := true.B
        state := State.invalidate
      }.otherwise {
        missEngine.io.authorize.valid := true.B
        missEngine.io.authorize.bits := missEngine.io.allocation.bits.entryId
        state := State.idle
      }
    }
  }

  when(state === State.invalidate) {
    val nextSent = invalidateSent | invalidateFire.asUInt
    val nextAcked = invalidateAcked | invalidateAckFire.asUInt
    invalidateSent := nextSent
    invalidateAcked := nextAcked
    when((nextAcked & invalidateTargets) === invalidateTargets) {
      when(invalidateForRange) {
        invalidateForRange := false.B
        advanceRange()
      }.elsewhen(invalidateForHostInv) {
        // The resident line was dropped when the invalidate was accepted;
        // there is nothing left to route.
        invalidateForHostInv := false.B
        state := State.hostRespond
      }.otherwise {
        when(invalidateForReplacement) {
          for (way <- 0 until ways) {
            when(Mux(atomicMode, atomicTargetWay, lookupVictimWay) === way.U) {
              sharers(way)(requestIndex) := 0.U
            }
          }
        }.otherwise {
          for (way <- 0 until ways) {
            when(lookupHitWay === way.U) {
              sharers(way)(requestIndex) := Mux(request.cacheClient && request.cacheResident, requesterOH, 0.U)
            }
          }
        }
        when(invalidateForMiss) {
          missEngine.io.authorize.valid := true.B
          missEngine.io.authorize.bits := missEntry
          invalidateForMiss := false.B
          state := State.idle
        }.otherwise {
          state := Mux(
            atomicMode,
            Mux(invalidateForReplacement || !atomicCacheable, State.atomicRead, State.atomicExtract),
            State.storeAllocate
          )
        }
      }
    }
  }

  io.hostInvalidateDone.valid := state === State.hostRespond || state === State.rangeRespond
  io.hostInvalidateDone.bits.lineAddress := hostInvAddress
  io.hostInvalidateDone.bits.endExclusive := Mux(rangeActive, rangeEnd, 0.U)
  io.hostInvalidateDone.bits.isRange := rangeActive
  when(io.hostInvalidateDone.fire) {
    hostInvMode := false.B
    rangeActive := false.B
    state := State.idle
  }

  when(state === State.storeAllocate && storeTable.io.allocate.fire) {
    when(cacheable && lookupHit) {
      for (way <- 0 until ways) {
        when(lookupHitWay === way.U) {
          valid(way) := validAfterRetirement(way).bitSet(requestIndex, false.B)
          sharers(way)(requestIndex) := 0.U
        }
      }
    }
    state := State.idle
  }

  when(blockingMemoryResponseFire) {
    lowerIssued := false.B
    when(state === State.atomicRead) {
      atomicFault := io.memoryResponse.bits.fault
      atomicLineData := io.memoryResponse.bits.readData
      state := Mux(io.memoryResponse.bits.fault, State.atomicRespond, State.atomicExtract)
    }.elsewhen(state === State.atomicWrite) {
      atomicFault := io.memoryResponse.bits.fault
      when(!io.memoryResponse.bits.fault && atomicCacheable) {
        for (way <- 0 until ways) {
          when(atomicTargetWay === way.U) {
            tags(way).io.writeEnable := true.B
            tags(way).io.writeAddress := requestIndex
            tags(way).io.writeData := requestTag
            data(way).io.writeEnable := true.B
            data(way).io.writeAddress := requestIndex
            data(way).io.writeData := atomicMergedLine
            valid(way) := validAfterRetirement(way).bitSet(requestIndex, true.B)
            sharers(way)(requestIndex) := 0.U
          }
        }
      }
      // A failed lower write may nevertheless have changed memory. Retaining
      // the old cached line would let a later atomic overwrite that side effect.
      when(io.memoryResponse.bits.fault && atomicCacheable) {
        for (way <- 0 until ways) {
          when(atomicTargetWay === way.U) {
            valid(way) := validAfterRetirement(way).bitSet(requestIndex, false.B)
            sharers(way)(requestIndex) := 0.U
          }
        }
      }
      state := State.atomicRespond
    }.otherwise {
      response := io.memoryResponse.bits
      response.transactionId := request.transactionId
      when(
        !io.memoryResponse.bits.fault && cacheableRead &&
          !request.isWrite
      ) {
        for (way <- 0 until ways) {
          when(lookupVictimWay === way.U) {
            tags(way).io.writeEnable := true.B
            tags(way).io.writeAddress := requestIndex
            tags(way).io.writeData := requestTag
            data(way).io.writeEnable := true.B
            data(way).io.writeAddress := requestIndex
            data(way).io.writeData := io.memoryResponse.bits.readData
            valid(way) := validAfterRetirement(way).bitSet(requestIndex, true.B)
            sharers(way)(requestIndex) := waiterSharers
          }
        }
        nextVictim(requestIndex) := followingWay(lookupVictimWay)
      }.elsewhen(
        !io.memoryResponse.bits.fault && cacheable &&
          request.isWrite && lookupHit
      ) {
        for (way <- 0 until ways) {
          when(lookupHitWay === way.U) {
            data(way).io.writeEnable := true.B
            data(way).io.writeAddress := requestIndex
            data(way).io.writeData := mergedBytes.asUInt
            sharers(way)(requestIndex) := Mux(request.cacheClient && request.cacheResident, requesterOH, 0.U)
          }
        }
        nextVictim(requestIndex) := followingWay(lookupHitWay)
      }
      state := State.respond
    }
  }

  when(state === State.atomicExtract) {
    atomicOldValue := atomicReadWord
    state := State.atomicExecute
  }

  when(state === State.atomicExecute) {
    atomicNewValue := atomicResult
    state := State.atomicWrite
  }

  private val anyAtomicResponseFire =
    VecInit(io.atomicResponse.map(_.fire)).asUInt.orR
  when(state === State.atomicRespond && anyAtomicResponseFire) {
    atomicMode := false.B
    state := State.idle
  }

  when(regularResponse.fire) {
    val remaining = responseWaiters &
      ~UIntToOH(regularResponse.bits.transactionId, maxOutstanding)
    responseWaiters := remaining
    when(!remaining.orR) { state := State.idle }
  }

  when(missEngine.io.fill.fire) {
    fillWriteValid := true.B
    fillWriteSet := missEngine.io.fill.bits.victimSet
    fillWriteWay := missEngine.io.fill.bits.victimWay
    fillWriteTag := missEngine.io.fill.bits.lineAddress(config.xLen - 1, offsetWidth + indexWidth)
    fillWriteData := missEngine.io.fill.bits.readData
    fillWriteSharers := missEngine.io.fill.bits.sharers
    fillWriteSharerUpdate := missEngine.io.fill.bits.sharerUpdate
    fillWriteFault := missEngine.io.fill.bits.fault
  }.elsewhen(fillWriteValid) {
    // The captured fill commits to the arrays one cycle after the handshake;
    // the write always completes in that cycle, so the stage self-clears.
    fillWriteValid := false.B
  }

  when(fillWriteCommit) {
    for (way <- 0 until ways) {
      when(fillWriteWay === way.U) {
        when(fillWriteSharerUpdate) {
          sharers(way)(fillWriteSet) := sharers(way)(fillWriteSet) | fillWriteSharers
        }.otherwise {
          tags(way).io.writeEnable := true.B
          tags(way).io.writeAddress := fillWriteSet
          tags(way).io.writeData := fillWriteTag
          data(way).io.writeEnable := true.B
          data(way).io.writeAddress := fillWriteSet
          data(way).io.writeData := fillWriteData
          valid(way) := validAfterRetirement(way).bitSet(fillWriteSet, true.B)
          sharers(way)(fillWriteSet) := fillWriteSharers
        }
      }
    }
    nextVictim(fillWriteSet) := followingWay(fillWriteWay)
  }
  // Mirror every real tag installation, including AMO and miss fills. The
  // valid directory bitmap gates uninitialized or evicted fingerprints.
  for (way <- 0 until ways) {
    when(tags(way).io.writeEnable) {
      directoryFingerprints(way).write(tags(way).io.writeAddress, fingerprint(tags(way).io.writeData))
    }
  }
}

/** Address-interleaved collection of independent L2 slices.
  *
  * Hits and coherence work in different slices proceed independently. The lower-memory adapter allocates global
  * transaction IDs and restores each slice's original MSHR/blocking ID on an out-of-order response.
  *
  * L2 shared by GPU clients, independent of the host CPU's L2. Invalidation and atomic channels provide GPU-internal
  * coherence only. The memoryRequest/memoryResponse port connects to the lower memory hierarchy.
  */
class SharedL2Cache(
    config: GpuConfig = GpuConfig(),
    sets: Int = 128,
    ways: Int = 4,
    lineBytes: Int = 64,
    maxOutstanding: Int = 8,
    numComputeUnits: Int = 2,
    transactionsPerCu: Int = 4,
    banks: Int = 2,
    requestQueueDepth: Int = 2,
    useSramBlackBoxes: Boolean = false
) extends Module {
  require(isPow2(banks) && banks > 0)
  require(sets % banks == 0)
  require(requestQueueDepth > 0)
  private val setsPerBank = sets / banks
  require(setsPerBank > 1 && isPow2(setsPerBank))
  private val offsetWidth = log2Ceil(lineBytes)
  private val bankWidth = math.max(1, log2Ceil(banks))
  private val bankBit = offsetWidth + log2Ceil(setsPerBank)

  val io = IO(new Bundle {
    val request = Flipped(Decoupled(new ComputeMemoryRequest(config, lineBytes, maxOutstanding)))
    val response = Decoupled(new ComputeMemoryResponse(lineBytes, maxOutstanding))
    val memoryRequest = Decoupled(new ComputeMemoryRequest(config, lineBytes, maxOutstanding))
    val memoryResponse = Flipped(Decoupled(new ComputeMemoryResponse(lineBytes, maxOutstanding)))
    val invalidate = Vec(numComputeUnits, Decoupled(new CacheLineInvalidate(config)))
    val invalidateDone = Vec(numComputeUnits, Flipped(Decoupled(new CacheLineInvalidate(config))))
    val atomicRequest = Vec(numComputeUnits, Flipped(Decoupled(new SharedAtomicRequest(config))))
    val atomicResponse = Vec(numComputeUnits, Decoupled(new SharedAtomicResponse(config)))
    val clearPerformanceCounters = Input(Bool())
    val performance = Output(new L2PerformanceCounters)
    val hostInvalidate = Flipped(Decoupled(new L2HostInvalidate(config)))
    val hostInvalidateDone = Decoupled(new L2HostInvalidate(config))

    /** No accepted transaction is unfinished: the request queues are empty, the FSM is idle, every load miss has
      * returned, every store has been lowered and acknowledged, and no client response awaits consumption. A completion
      * that fires while `drained` is true therefore implies the store drain reached the lower memory.
      */
    val drained = Output(Bool())
  })

  private val slices = Seq.tabulate(banks)(bank =>
    Module(
      new SharedL2Slice(
        config,
        setsPerBank,
        ways,
        lineBytes,
        maxOutstanding,
        numComputeUnits,
        transactionsPerCu,
        useSramBlackBoxes,
        bank,
        banks
      )
    )
  )
  slices.foreach(_.io.clearPerformanceCounters := io.clearPerformanceCounters)
  io.performance.loadHits := slices.map(_.io.performance.loadHits).reduce(_ +& _)
  io.performance.loadMisses := slices.map(_.io.performance.loadMisses).reduce(_ +& _)
  io.performance.mshrMerges := slices.map(_.io.performance.mshrMerges).reduce(_ +& _)
  io.performance.storesAccepted :=
    slices.map(_.io.performance.storesAccepted).reduce(_ +& _)
  io.performance.storeBlockedCycles :=
    slices.map(_.io.performance.storeBlockedCycles).reduce(_ +& _)

  /** XOR interleaving keeps the slice's existing index/tag decomposition while spreading adjacent cache lines across
    * banks. Using only the upper set bits made every short sequential DMA burst target one blocking slice.
    */
  private def selectBank(address: UInt): UInt =
    if (banks == 1) 0.U
    else
      address(bankBit + bankWidth - 1, bankBit) ^
        address(offsetWidth + bankWidth - 1, offsetWidth)

  // Capture the host range before waiting for quiescence. Stop *new* ingress
  // on the same edge, but let all already accepted queues/transactions retire.
  private object RangeState extends ChiselEnum {
    val idle, drain, send, waiting, respond = Value
  }
  private val rangeState = RegInit(RangeState.idle)
  private val rangeRequest = Reg(new L2HostInvalidate(config))
  private val rangeBank = Reg(UInt(bankWidth.W))
  private val yieldRequest = RegInit(false.B)
  private val yieldAtomic = RegInit(false.B)
  private val hostInvalidateBusy = RegInit(false.B)
  private val hostInvalidateOwner = Reg(UInt(bankWidth.W))
  private val anyAtomicWaiting = VecInit(io.atomicRequest.map(_.valid)).asUInt.orR
  private val rangeWellFormed = !io.hostInvalidate.bits.lineAddress(offsetWidth - 1, 0).orR &&
    !io.hostInvalidate.bits.endExclusive(offsetWidth - 1, 0).orR &&
    io.hostInvalidate.bits.endExclusive > io.hostInvalidate.bits.lineAddress &&
    io.hostInvalidate.bits.endExclusive <= (BigInt(1) << config.xLen).U
  private val rangeMayClaim = rangeState === RangeState.idle &&
    !hostInvalidateBusy && !yieldRequest && !yieldAtomic
  // Block new ingress conservatively as soon as an eligible range is offered.
  // Keep its full-width bounds check out of the slice arbitration/ready path;
  // only an actually accepted, well-formed range captures ownership below.
  private val claimOffer = io.hostInvalidate.valid && io.hostInvalidate.bits.isRange &&
    rangeMayClaim
  private val claimRange = claimOffer && rangeWellFormed
  private val rangeBlocking = rangeState === RangeState.drain ||
    rangeState === RangeState.send || rangeState === RangeState.waiting
  private val blockIngress = claimOffer || rangeBlocking
  private val transactionsDrained = Wire(Bool())
  private val probeChannelsDrained = Wire(Vec(numComputeUnits, Bool()))
  when(yieldRequest && (!io.request.valid || io.request.fire)) { yieldRequest := false.B }
  when(yieldAtomic && (!anyAtomicWaiting || VecInit(io.atomicRequest.map(_.fire)).asUInt.orR)) {
    yieldAtomic := false.B
  }
  when(claimRange) {
    rangeRequest := io.hostInvalidate.bits
    rangeState := RangeState.drain
  }
  when(io.hostInvalidate.valid && io.hostInvalidate.bits.isRange) {
    assert(rangeWellFormed, "host range must carry aligned full-width physical bounds")
  }
  when(rangeState === RangeState.drain && transactionsDrained) {
    rangeBank := 0.U
    rangeState := RangeState.send
  }

  private val requestBank = selectBank(io.request.bits.address)
  private val requestQueues = Seq.fill(banks)(
    Module(
      new Queue(
        new ComputeMemoryRequest(config, lineBytes, maxOutstanding),
        requestQueueDepth,
        pipe = true,
        flow = true
      )
    )
  )
  for (bank <- 0 until banks) {
    requestQueues(bank).io.enq.valid :=
      io.request.valid && !blockIngress && requestBank === bank.U
    requestQueues(bank).io.enq.bits := io.request.bits
    slices(bank).io.request <> requestQueues(bank).io.deq
  }
  io.request.ready :=
    !blockIngress && VecInit(requestQueues.map(_.io.enq.ready))(requestBank)

  private val responseArbiter = Module(new RRArbiter(new ComputeMemoryResponse(lineBytes, maxOutstanding), banks))
  for (bank <- 0 until banks) {
    responseArbiter.io.in(bank) <> slices(bank).io.response
  }
  io.response <> responseArbiter.io.out

  // Host line invalidate: route to the owning bank, one at a time, and hold
  // off new work until the slice drops the line and its L1 holders ack.
  private val hostInvalidateBank = selectBank(io.hostInvalidate.bits.lineAddress)
  private val hostInvalidateSliceReady =
    VecInit(slices.map(_.io.hostInvalidate.ready))(hostInvalidateBank)
  for (bank <- 0 until banks) {
    slices(bank).io.hostInvalidate.valid :=
      Mux(
        rangeState === RangeState.send,
        rangeBank === bank.U,
        io.hostInvalidate.valid && !io.hostInvalidate.bits.isRange &&
          rangeState === RangeState.idle && !hostInvalidateBusy &&
          hostInvalidateBank === bank.U
      )
    slices(bank).io.hostInvalidate.bits := Mux(rangeState === RangeState.send, rangeRequest, io.hostInvalidate.bits)
    slices(bank).io.hostInvalidateDone.ready :=
      (rangeState === RangeState.waiting && rangeBank === bank.U) ||
        (hostInvalidateBusy && hostInvalidateOwner === bank.U && io.hostInvalidateDone.ready)
    when(rangeState === RangeState.send && slices(bank).io.hostInvalidate.fire) {
      rangeState := RangeState.waiting
    }
    when(rangeState === RangeState.waiting && slices(bank).io.hostInvalidateDone.fire) {
      assert(
        slices(bank).io.hostInvalidateDone.bits.asUInt === rangeRequest.asUInt,
        "range bank must acknowledge the exact owned bounds"
      )
      when(rangeBank === (banks - 1).U) {
        rangeState := RangeState.respond
        yieldRequest := io.request.valid
        yieldAtomic := anyAtomicWaiting
      }.otherwise {
        rangeBank := rangeBank + 1.U
        rangeState := RangeState.send
      }
    }
  }
  io.hostInvalidate.ready := Mux(
    io.hostInvalidate.bits.isRange,
    rangeMayClaim && rangeWellFormed,
    rangeState === RangeState.idle && !hostInvalidateBusy && hostInvalidateSliceReady
  )
  when(io.hostInvalidate.fire && !io.hostInvalidate.bits.isRange) {
    hostInvalidateBusy := true.B
    hostInvalidateOwner := hostInvalidateBank
  }
  private val lineDoneValid = hostInvalidateBusy &&
    (if (banks == 1) slices.head.io.hostInvalidateDone.valid
     else VecInit(slices.map(_.io.hostInvalidateDone.valid))(hostInvalidateOwner))
  private val lineDoneBits =
    (if (banks == 1) slices.head.io.hostInvalidateDone.bits
     else VecInit(slices.map(_.io.hostInvalidateDone.bits))(hostInvalidateOwner))
  io.hostInvalidateDone.valid := rangeState === RangeState.respond || lineDoneValid
  io.hostInvalidateDone.bits := Mux(rangeState === RangeState.respond, rangeRequest, lineDoneBits)
  when(io.hostInvalidateDone.fire) {
    when(rangeState === RangeState.respond) { rangeState := RangeState.idle }
      .otherwise { hostInvalidateBusy := false.B }
  }

  private val lowerResponsesDrained = Wire(Bool())
  io.drained := slices.map(_.io.drained).reduce(_ && _) && lowerResponsesDrained &&
    !hostInvalidateBusy && rangeState === RangeState.idle && !io.hostInvalidate.valid &&
    requestQueues.map(q => q.io.enq.ready && !q.io.deq.valid).reduce(_ && _)

  for (cu <- 0 until numComputeUnits) {
    val atomicBank = selectBank(io.atomicRequest(cu).bits.address)
    for (bank <- 0 until banks) {
      slices(bank).io.atomicRequest(cu).valid :=
        io.atomicRequest(cu).valid && !blockIngress && atomicBank === bank.U
      slices(bank).io.atomicRequest(cu).bits := io.atomicRequest(cu).bits
    }
    io.atomicRequest(cu).ready :=
      !blockIngress && VecInit(slices.map(_.io.atomicRequest(cu).ready))(atomicBank)

    val atomicResponseArbiter = Module(new RRArbiter(new SharedAtomicResponse(config), banks))
    for (bank <- 0 until banks) {
      atomicResponseArbiter.io.in(bank) <> slices(bank).io.atomicResponse(cu)
    }
    io.atomicResponse(cu) <> atomicResponseArbiter.io.out
  }

  // One outstanding invalidation per L1 is sufficient because each private
  // DCache itself accepts a new probe only after acknowledging the previous.
  for (cu <- 0 until numComputeUnits) {
    val invalidateArbiter = Module(new RRArbiter(new CacheLineInvalidate(config), banks))
    val invalidateBusy = RegInit(false.B)
    val invalidateOwner = Reg(UInt(bankWidth.W))
    probeChannelsDrained(cu) := !invalidateBusy
    for (bank <- 0 until banks) {
      invalidateArbiter.io.in(bank).valid :=
        slices(bank).io.invalidate(cu).valid && !invalidateBusy
      invalidateArbiter.io.in(bank).bits := slices(bank).io.invalidate(cu).bits
      slices(bank).io.invalidate(cu).ready :=
        invalidateArbiter.io.in(bank).ready && !invalidateBusy
      slices(bank).io.invalidateDone(cu).valid :=
        io.invalidateDone(cu).valid && invalidateBusy &&
          invalidateOwner === bank.U
      slices(bank).io.invalidateDone(cu).bits := io.invalidateDone(cu).bits
    }
    io.invalidate(cu).valid := invalidateArbiter.io.out.valid && !invalidateBusy
    io.invalidate(cu).bits := invalidateArbiter.io.out.bits
    invalidateArbiter.io.out.ready := io.invalidate(cu).ready && !invalidateBusy
    when(io.invalidate(cu).fire) {
      invalidateBusy := true.B
      invalidateOwner := invalidateArbiter.io.chosen
    }
    io.invalidateDone(cu).ready := invalidateBusy && (if (banks == 1) {
                                                        slices.head.io.invalidateDone(cu).ready
                                                      } else {
                                                        VecInit(slices.map(_.io.invalidateDone(cu).ready))(
                                                          invalidateOwner
                                                        )
                                                      })
    when(io.invalidateDone(cu).fire) { invalidateBusy := false.B }
  }

  // Allocate lower-port IDs independently of CU transaction IDs. This avoids
  // collisions with internal AMO refill/write traffic and permits responses
  // from different slices to return out of order.
  private val memoryArbiter = Module(new RRArbiter(new ComputeMemoryRequest(config, lineBytes, maxOutstanding), banks))
  // Each route owns one (bank, slice ID) pair, including while either queue
  // holds the transaction. The slice keeps the full requester ID locally.
  // Lowest-free allocation can therefore never reach a higher directory row.
  private val lowerIds = new L2LowerIds(config, maxOutstanding)
  private[opengpu] val lowerEntries = lowerIds.directoryEntries(banks)
  private val lowerIndexWidth = log2Ceil(lowerEntries)
  private val sliceIdWidth = log2Ceil(lowerIds.perBank)
  private val lowerValid = RegInit(0.U(lowerEntries.W))
  private val lowerOwner = Mem(lowerEntries, UInt(bankWidth.W))
  private val lowerOriginalId = Mem(lowerEntries, UInt(sliceIdWidth.W))
  private val freeLower = ~lowerValid
  private val hasFreeLower = freeLower.orR
  // Keep the exact lowest-free-ID policy, including the all-zero fallback,
  // without building a priority mux across every outstanding transaction.
  private val allocatedLowerId = L2PriorityEncoder(freeLower)
  // Register the lower response before the ID-directory lookup and
  // per-bank ready selection. Two entries preserve a response per clock when
  // the destination accepts them; no downstream ready path reaches the port.
  private val lowerResponseQueue = Module(
    new Queue(new ComputeMemoryResponse(lineBytes, maxOutstanding), 2, pipe = false, flow = false)
  )
  lowerResponseQueue.io.enq <> io.memoryResponse
  // Check the full external ID before allowing a narrow index to select a live route.
  private def liveLower(id: UInt): Bool = id < lowerEntries.U && lowerValid(id(lowerIndexWidth - 1, 0))
  private val responseId = lowerResponseQueue.io.deq.bits.transactionId(lowerIndexWidth - 1, 0)
  private val responseValid = liveLower(lowerResponseQueue.io.deq.bits.transactionId)
  // Share each asynchronous read across all bank routing consumers.
  private val responseOwner = lowerOwner(responseId)
  private val responseOriginalId = lowerOriginalId(responseId)
  for (bank <- 0 until banks) {
    memoryArbiter.io.in(bank).valid := slices(bank).io.memoryRequest.valid
    memoryArbiter.io.in(bank).bits := slices(bank).io.memoryRequest.bits
    slices(bank).io.memoryRequest.ready := memoryArbiter.io.in(bank).ready
    slices(bank).io.memoryResponse.valid :=
      lowerResponseQueue.io.deq.valid && responseValid && responseOwner === bank.U
    slices(bank).io.memoryResponse.bits := lowerResponseQueue.io.deq.bits
    slices(bank).io.memoryResponse.bits.transactionId :=
      responseOriginalId
  }
  // Reserve the lower ID when a request enters the one-entry output queue.
  // A lower response can free a smaller ID while the output is stalled;
  // selecting the ID directly at the output would then change a held offer.
  private val lowerRequestQueue = Module(
    new Queue(new ComputeMemoryRequest(config, lineBytes, maxOutstanding), 1, pipe = true, flow = true)
  )
  lowerRequestQueue.io.enq.valid := memoryArbiter.io.out.valid && hasFreeLower
  lowerRequestQueue.io.enq.bits := memoryArbiter.io.out.bits
  lowerRequestQueue.io.enq.bits.transactionId := allocatedLowerId
  memoryArbiter.io.out.ready := lowerRequestQueue.io.enq.ready && hasFreeLower
  io.memoryRequest <> lowerRequestQueue.io.deq
  when(memoryArbiter.io.out.valid) {
    assert(memoryArbiter.io.out.bits.transactionId < lowerIds.perBank.U, "L2 slice issued an unknown lower ID")
    if (lowerEntries < maxOutstanding) {
      assert(hasFreeLower, "L2 lower routes exhausted before all slice slots were occupied")
    }
  }
  when(lowerRequestQueue.io.enq.fire) {
    lowerOwner.write(allocatedLowerId, memoryArbiter.io.chosen)
    lowerOriginalId.write(allocatedLowerId, memoryArbiter.io.out.bits.transactionId(sliceIdWidth - 1, 0))
  }
  lowerResponseQueue.io.deq.ready := responseValid && (if (banks == 1) {
                                                         slices.head.io.memoryResponse.ready
                                                       } else {
                                                         VecInit(slices.map(_.io.memoryResponse.ready))(responseOwner)
                                                       })
  private val newlyAllocatedLower =
    Mux(lowerRequestQueue.io.enq.fire, UIntToOH(allocatedLowerId, lowerEntries), 0.U(lowerEntries.W))
  private val retiredLower =
    Mux(lowerResponseQueue.io.deq.fire, UIntToOH(responseId, lowerEntries), 0.U(lowerEntries.W))
  when(lowerRequestQueue.io.enq.fire || lowerResponseQueue.io.deq.fire) {
    // Retirement retains the original later-assignment priority, including
    // the same-ID case. Normally allocation uses an old-state free ID, so
    // it cannot choose the outstanding ID being retired in this cycle.
    lowerValid := (lowerValid | newlyAllocatedLower) & ~retiredLower
  }
  lowerResponsesDrained := !lowerValid.orR && !lowerResponseQueue.io.deq.valid
  // Do not use the public drained output: it deliberately includes the host
  // operation itself. All pre-claim traffic must make progress during drain.
  transactionsDrained := slices.map(_.io.drained).reduce(_ && _) &&
    requestQueues.map(q => !q.io.deq.valid).reduce(_ && _) &&
    lowerResponsesDrained && !lowerRequestQueue.io.deq.valid &&
    !io.response.valid && !VecInit(io.atomicResponse.map(_.valid)).asUInt.orR &&
    probeChannelsDrained.asUInt.andR && !hostInvalidateBusy
  when(io.memoryResponse.valid) {
    assert(
      liveLower(io.memoryResponse.bits.transactionId),
      "L2 lower response must reference an outstanding transaction"
    )
  }
}
