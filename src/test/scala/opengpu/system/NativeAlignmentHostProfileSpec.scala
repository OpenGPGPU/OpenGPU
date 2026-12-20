package opengpu.system

import opengpu.config.GpuConfig
import opengpu.graphics._
import opengpu.testutil.GraphicsTestResolution
import org.scalatest.flatspec.AnyFlatSpec

class NativeAlignmentHostProfileSpec extends AnyFlatSpec {
  it should "advertise bounded compute texel fetches independently of buffer bounds" in {
    val p = NativeAlignmentHostProfile.target
    val original = p.requiredDiscovery.toMap
    val bounded = p.copy(computeTexelFetchBoundsAvailable = true).requiredDiscovery.toMap
    assert(ComputeResourceCapabilities.computeTexelFetchBounds == (1 << 26))
    assert((original(0x368) & (1 << 26)) == 0)
    assert(bounded == original.updated(0x368, original(0x368) | (1 << 26)))
    assertThrows[IllegalArgumentException] {
      ComputeResourceCapabilities.words(
        opengpu.config.ComputeResourceProfile(p.execution, p.computeUnits, p.axiDataBytes),
        computeTexelFetchBoundsAvailable = true
      )
    }
  }

  it should "advertise compute bounds only on request and only with all three transports" in {
    val p = NativeAlignmentHostProfile.target
    val original = p.requiredDiscovery.toMap
    val bounded = p.copy(computeBufferBoundsAvailable = true).requiredDiscovery.toMap
    assert(ComputeResourceCapabilities.computeBufferBounds == (1 << 25))
    assert((original(0x368) & (1 << 25)) == 0)
    assert(bounded == original.updated(0x368, original(0x368) | (1 << 25)))
    for (missing <- 0 to 2) {
      assertThrows[IllegalArgumentException] {
        ComputeResourceCapabilities.words(
          opengpu.config.ComputeResourceProfile(p.execution, p.computeUnits, p.axiDataBytes),
          storageAvailable = missing != 0,
          computeUniformAvailable = missing != 1,
          atomicCounterAvailable = missing != 2,
          computeBufferBoundsAvailable = true
        )
      }
    }
  }

  it should "bind the product dimensions, full capacities and all integrated discovery blocks" in {
    val p = NativeAlignmentHostProfile.target
    assert(NativeAlignmentHostProfile.id == "two-cu-vga60-v2")
    assert(p.computeUnits == 2 && p.execution.lanes == 16 && p.execution.warps == 8)
    assert(p.graphics.screenWidth == 640 && p.graphics.screenHeight == 480)
    assert(p.transactionsPerCu == 16 && p.axiDataBytes == 32)
    assert(p.execution.l2Sets * p.execution.l2Ways * 64 == 131072)
    assert(p.native.engines == 4 && p.native.pagedCapacity == 65536)
    assert(p.native.renderTargetExtent.contains((2048, 2048)))
    assert(p.native.vertex.input.attributes == 16 && p.native.vertex.input.bindings == 16)
    assert(p.native.vertex.varyings == 16 && p.native.fragment.colors == 4)
    assert(p.native.payload.get.capacityBytes == 524288 && p.native.transformFeedback)
    val words = p.requiredDiscovery.toMap
    assert(p.requiredDiscovery.size == 72 && words.size == 72)
    assert(words(0x368) == 0x7fff && words(0x36c) == 2)
    val floating = p.copy(imageFloatExchange = true)
    assert(
      floating.requiredDiscovery.toMap.apply(0x368) == (words(0x368) | ComputeResourceCapabilities.imageFloatExchange)
    )
    assert(floating.requiredDiscovery.filterNot(_._1 == 0x368) == p.requiredDiscovery.filterNot(_._1 == 0x368))
    assert(floating.execution == p.execution && floating.native == p.native && floating.computeUnits == 2)
    assert(words(0x160) == BigInt("474e4303", 16) && words(0x174) == BigInt("08000800", 16))
    for (
      (base, magic, count) <- Seq(
        (0x340, "47434901", 8),
        (0x240, "47515601", 8),
        (0x260, "47464301", 8),
        (0x280, "47515001", 8),
        (0x3a0, "47554301", 16)
      )
    ) {
      assert(words(base) == BigInt(magic, 16) && words(base + 4) == count)
      assert((0 until count).forall(n => words.contains(base + 4 * n)))
    }
    assert(
      !NativeAlignmentHostProfile.nativeGeometryDraw && !NativeAlignmentHostProfile.nativeAdvancedBlend
        && !NativeAlignmentHostProfile.nativePatchShaderImages
    )
  }

  it should "freeze the exact protected joint geometry target and independent GJP2 discovery" in {
    val p = NativeAlignmentHostProfile.protectedJointGeometryTarget
    assert(p.computeUnits == 2 && p.execution.lanes == 16 && p.execution.warps == 8)
    assert(p.native.engines == 4 && p.native.pagedCapacity == 65536 && p.native.nativeGeometry)
    assert(p.native.payload.contains(ShaderPayloadConfig(524288, 69632, 5, 12)))
    assert(p.nativeProtectedSources && p.nativeGeometryTransport && p.tessellationUniforms)
    assert(p.jointTessellationGeometryNative && !p.jointTessellationNative)
    assert(!p.native.sampleShading && !p.tessellationSampleShading)
    assert(!p.native.storage.nativeAdvancedDraws && p.native.transformFeedback)
    assert(p.requiredDiscovery.size == 100)
    val words = p.requiredDiscovery.toMap
    assert(words(0x368) == 0x8b67ff)
    assert(words(0x160) == 0x474e4305 && words(0x168) == 0x474e4a02)
    assert(words(0x17c) == BigInt("8813db02", 16))
    assert(
      (0 until 4).map(i => words(0x600 + 4 * i)) ==
        Seq[BigInt](0x474a5002, 0x8038ff, 0x08100207, BigInt("8ce58b2c", 16))
    )
    assert(
      p.requiredDiscovery.filter { case (address, _) => address >= 0x500 && address < 0x520 } ==
        NativeGeometryTransportCapabilities.words.zipWithIndex.map { case (word, index) =>
          (NativeGeometryTransportCapabilities.base + 4 * index, word)
        }
    )
  }

  it should "discover verified advanced blend on the protected joint geometry route" in {
    val baseline = NativeAlignmentHostProfile.protectedJointGeometryFeedbackTarget.copy(
      jointGeometryCheckedTextures = true
    )
    val advanced = baseline.copy(native =
      baseline.native.copy(
        storage = baseline.native.storage.copy(advancedBlend = true, nativeAdvancedDraws = true)
      )
    )
    val words = advanced.requiredDiscovery.toMap
    assert(advanced.requiredDiscovery.size == 108 && words.size == 108)
    assert(words(0x368) == 0x18be7ff && words(0x604) == 0x80fdff)
    assert(words(0x600) == 0x474a5005)
    assert(
      NativeAdvancedBlendCapabilities.words.zipWithIndex.forall { case (word, index) =>
        words(NativeAdvancedBlendCapabilities.base + index * 4) == word
      }
    )
    assert(baseline.requiredDiscovery.toMap.apply(0x604) == 0x80fcff)
  }

  it should "reject missing resource transaction capacity, feedback and translated image ownership" in {
    val p = NativeAlignmentHostProfile.target
    intercept[IllegalArgumentException](p.copy(transactionsPerCu = 8))
    intercept[IllegalArgumentException](p.copy(native = p.native.copy(transformFeedback = false)))
    intercept[IllegalArgumentException](p.copy(native = p.native.copy(translateImageViews = false)))
    intercept[IllegalArgumentException](p.copy(native = p.native.copy(payload = None)))
  }

  it should "derive the GJP3 profile from the independent protected GS pixel-mask setting" in {
    val baseline = NativeAlignmentHostProfile.protectedJointGeometryTarget
    val mask = NativeAlignmentHostProfile.protectedJointGeometryPixelMaskTarget
    assert(mask.jointGeometryMaskControl && mask.copy(jointGeometryMaskControl = false) == baseline)
    assert(mask.requiredDiscovery.dropRight(4) == baseline.requiredDiscovery.dropRight(4))
    assert(
      mask.requiredDiscovery.takeRight(4).map(_._2) ==
        Seq[BigInt](0x474a5003, 0x8078ff, 0x08100207, BigInt("8ce58b2c", 16))
    )
    intercept[IllegalArgumentException](mask.copy(jointTessellationGeometryNative = false))
    intercept[IllegalArgumentException](mask.copy(nativeGeometryTransport = false))
    intercept[IllegalArgumentException](mask.copy(native = mask.native.copy(sampleShading = true)))
    intercept[IllegalArgumentException](mask.copy(execution = mask.execution.copy(warps = 4)))
  }

  it should "elaborate the complete feature connections together in a bounded host" in {
    val gpu = GpuConfig(lanes = 4, warps = 2, l2Sets = 8, l2Ways = 2)
    val g = GraphicsConfig(
      screenWidth = math.min(4, GraphicsTestResolution.width),
      screenHeight = math.min(4, GraphicsTestResolution.height)
    )
    val p = VertexShaderStageConfig(VertexInputFetchConfig(2, 2), 2)
    val f = FragmentShaderConfig(2, 4)
    val n = NativeBinnedGraphicsConfig(
      p,
      f,
      engines = 1,
      pageBytes = 128,
      writeCredits = 2,
      tileSlots = 1,
      pagedCapacity = 8,
      transformFeedback = true,
      payload = Some(ShaderPayloadConfig(capacityBytes = 4096, maxPayloadBytes = 1024, owners = 2, ports = 4))
    )
    val profile = NativeAlignmentHostConfig(g, gpu, computeUnits = 2, native = n, imageFloatExchange = true)
    val circuit = circt.stage.ChiselStage.elaborate(new NativeAlignmentHostSystemAxi(profile))
    val required = Set(
      "TessellationNativeQuadJobImage",
      "TessellationNativeThreeDomainJobImage",
      "TessellationHostShaderRouter",
      "NativeVisibilityQueryEngine",
      "NativePrimitiveQueryEngine",
      "TransformFeedbackOwnerTransfer",
      "TypedFragmentImageStateReader",
      "ShaderImageCuService",
      "ShaderImageAtomicCuService",
      "StorageVectorCuService",
      "StorageAtomicVectorCuService",
      "ComputeUniformCuService",
      "ComputeTextureCuService",
      "AtomicCounterVectorCuService",
      "IndirectDispatchReader"
    )
    val found = circuit.lazilySerialize.iterator.foldLeft(Set.empty[String]) { (seen, part) =>
      seen ++ required.filter(part.contains)
    }
    assert(found == required)
  }
}
