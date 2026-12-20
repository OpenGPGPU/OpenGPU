#!/usr/bin/env python3
"""Check that boundary edits cannot silently omit system regressions."""
from pathlib import Path
import json
import re
import subprocess
import shutil
import tempfile

root = Path(__file__).resolve().parents[1]


def select(path):
    return subprocess.check_output(
        ["bash", "scripts/select_tests.sh", path], cwd=root, text=True
    ).split()


def shard_cmd(*args):
    return subprocess.check_output(
        ["bash", "scripts/ci_shard_tests.sh", *args], cwd=root, text=True
    ).strip()


for path in (
    "graphics/RenderHost.scala",
    "command/GpuCommandRouter.scala",
    "dma/CopyEngine.scala",
    "core/memory/TranslatedWordClient.scala",
    "system/GpuHostAxi.scala",
):
    selected = select("src/main/scala/opengpu/" + path)
    assert "opengpu.system.*" in selected, (path, selected)
    assert "opengpu.graphics.*" in selected, (path, selected)
assert select("src/main/scala/opengpu/config/GpuConfig.scala") == ["ALL"]
assert select("src/main/scala/yunsuan/fpu/FloatFMA.scala") == ["ALL"]
assert select("README.md") == ["NONE"]
assert select(".github/workflows/scala_test.yml") == ["ALL"]
assert select("scripts/select_tests.sh") == ["ALL"]
assert select("scripts/ci_telemetry_coverage.py") == ["ALL"]
assert select("scripts/ci_local_only_suites.txt") == ["ALL"]
vector_selected = select("src/main/scala/opengpu/core/vector/VectorFdivAlu.scala")
assert "opengpu.core.vector.*" in vector_selected, vector_selected
assert "opengpu.core.backend.VectorBackendSpec" in vector_selected, vector_selected

# CI shard partition: every Spec belongs to exactly one shard, except the
# desktop scaling sweeps that local `sbt test` still runs. Selection
# intersects so a graphics-only change only schedules the graphics runner.
def declared_suites(path):
    source = path.read_text()
    package = re.search(r"^package\s+([\w.]+)", source, re.M).group(1)
    return {
        package + "." + match.group(1)
        for match in re.finditer(r"^(?:final\s+)?class\s+(\w+Spec)\b", source, re.M)
    }


suites_by_file = {
    str(p.relative_to(root / "src/test/scala").with_suffix("")).replace("/", "."):
        declared_suites(p)
    for p in (root / "src/test/scala").rglob("*Spec.scala")
}
all_specs = set().union(*suites_by_file.values())
ci_skip_files = {
    "opengpu.system.FullPoolRuntimeScalingSpec",
    "opengpu.system.RuntimeSharedGraphicsPerformanceSpec",
    "opengpu.system.FullPoolTextureScalingSpec",
    "opengpu.system.PersistentTileHostAxiSpec",
    "opengpu.system.PersistentTileStoreFaultSpec",
    "opengpu.system.PersistentTileTextureVisibilitySpec",
    "opengpu.system.PersistentTileProductMsaaSpec",
    "opengpu.system.DrmProgrammableMsaaAxiSpec",
    "opengpu.system.DrmFragmentImageAxiSpec",
    "opengpu.system.DrmComputeProgramReplaySpec",
    "opengpu.system.GpuSystemPayloadSpec",
    "opengpu.system.SharedPayloadClientSystemSpec",
}
ci_skip = set().union(*(suites_by_file[name] for name in ci_skip_files))
local_only = {line.strip() for line in (root / "scripts/ci_local_only_suites.txt").read_text().splitlines()
              if line.strip() and not line.lstrip().startswith("#")}
assert local_only <= all_specs
assert "opengpu.graphics.NativeFourEngineDefaultHostAxiSpec" in local_only
geometry_ci_suites = {
    "opengpu.graphics.TessellationJointGeometryHostProtocolSpec",
    "opengpu.graphics.TessellationGeometryRawBridgeSpec",
    "opengpu.system.TessellationGeometryPipelineControlSpec",
    "opengpu.system.TessellationGeometryPatchDispatchSpec",
    "opengpu.system.TessellationJointGeometryNativeControllerSpec",
    "opengpu.system.TessellationJointIsolineGeometryParentSpec",
    "opengpu.system.TessellationJointTriangleGeometryParentSpec",
    "opengpu.system.TessellationJointQuadGeometryParentSpec",
    "opengpu.system.TessellationJointThreeDomainGeometrySpec",
    "opengpu.system.TessellationJointGeometryRangeInvalidationGateSpec",
    "opengpu.system.TessellationGeometryVertexRangeControlSpec",
    "opengpu.system.TessellationGeometryVertexTypedRangeTagSpec",
    "opengpu.graphics.TessellationGeometryClientTransportSpec",
    "opengpu.graphics.TessellationGeometryVertexTupleSpec",
    "opengpu.system.TessellationJointGeometryJobCaptureReaderSpec",
    "opengpu.system.TessellationJointGeometryAttachmentReaderSpec",
    "opengpu.graphics.WindowPrimitiveRecordFaultPrioritySpec",
    "opengpu.graphics.TessellationVertexShaderRouterSpec",
    "opengpu.testutil.GpuSimInlineVerificationSpec",
}
assert geometry_ci_suites <= all_specs
assert "opengpu.system.TessellationJointGeometryParentSpec" not in all_specs
assert geometry_ci_suites.isdisjoint(local_only)
assert "opengpu.graphics.SharedShaderTaskRouterSpec" in local_only
assert "opengpu.graphics.tessellation.TessellationSampleImageSharedSystemSpec" in local_only
assert "opengpu.graphics.tessellation.TessellationSampleImageOpsSharedSystemSpec" in local_only
assert "opengpu.graphics.NativeLayeredFourImageSpec" in local_only
assert "opengpu.graphics.NativeLayeredSamplePlaneSpec" in local_only
assert "opengpu.core.memory.SharedL2CacheSpec" in local_only
assert "opengpu.core.GpuComputeUnitImageAtomicOpsSpec" in local_only
assert "opengpu.core.GpuComputeUnitImageAtomicL2Spec" in local_only
assert "opengpu.system.GpuSystemImageAtomicSpec" in local_only
assert "opengpu.system.GpuHostImageAtomicCommandSpec" in local_only
ci_skip.update(local_only)
# Graphics HostAxiSpec suites elaborate full GPU systems and stay local.
ci_skip.update(suite for suite in all_specs
               if suite.startswith("opengpu.graphics.") and suite.endswith("HostAxiSpec"))
graphics_shards = tuple(f"graphics-{i}" for i in range(16))
texture_shards = tuple(f"system-tex-{i}" for i in range(8))
wide_shards = tuple(f"system-wide-{i}" for i in range(4))
shards = graphics_shards + (
    "system-mem",
    "system-host",
    "system-walk",
) + texture_shards + wide_shards + (
    "system-core",
    "system-rt-narrow",
    "system-rt-16",
    "system-rt-32",
    "system-rt-batch",
    "system-pool",
    "core-a",
    "core-b",
)
assigned = {}
populated_shards = []
for shard in shards:
    suites = shard_cmd("suites", shard, "ALL").split()
    if suites:
        populated_shards.append(shard)
    for suite in suites:
        assert suite not in assigned, (suite, assigned[suite], shard)
        assigned[suite] = shard
assert set(assigned) == all_specs - ci_skip, (
    sorted(all_specs - ci_skip - set(assigned)),
    sorted(set(assigned) - (all_specs - ci_skip)),
)
assert ci_skip.isdisjoint(assigned)
assert assigned["opengpu.graphics.TessellationJointGeometryHostProtocolSpec"].startswith("graphics-")
assert assigned["opengpu.system.TileBinHostMemoryFabricJointClearSpec"] == "system-mem"
assert "opengpu.system.TessellationJointEmptyFrameSpec" in local_only
assert "opengpu.system.TessellationGeometryParentElaborationSpec" in local_only
assert "opengpu.graphics.TypedReplayEmptyStateSpec" in local_only
assert assigned["opengpu.system.GpuHostAxiOwnershipSpec"] == "system-mem"
assert assigned["opengpu.system.ComputeResourceCapabilitiesAxiSpec"] == "system-mem"
assert assigned["opengpu.system.NativeAdvancedBlendCapabilitiesAxiSpec"] == "system-mem"
assert assigned["opengpu.system.NativeDescriptorPreflightCapabilitiesAxiSpec"] == "system-mem"
assert assigned["opengpu.system.NativeGeometryTransportCapabilitiesAxiSpec"] == "system-mem"
assert assigned["opengpu.system.NativeLayeredProductFixturesSpec"] == "system-core"
assert assigned["opengpu.system.NativeSampleLayeredProductFixturesSpec"] == "system-core"
assert assigned["opengpu.system.NativeUniformCapabilitiesAxiSpec"] == "system-mem"
assert assigned["opengpu.system.NativeRgba8TextureMemoryFabricSpec"] == "system-mem"
assert assigned["opengpu.system.ComputeResourceFullHostSpec"] == "system-host"
assert assigned["opengpu.system.HostExecutionAvailabilitySpec"] == "system-host"
assert assigned["opengpu.system.GpuHostIndirectComputeSpec"] == "system-host"
assert assigned["opengpu.system.GpuHostImageCommandSpec"] == "system-host"
assert assigned["opengpu.system.GpuHostStorageCommandSpec"] == "system-host"
assert assigned["opengpu.system.GpuHostComputeUniformCommandSpec"] == "system-host"
assert assigned["opengpu.system.GpuSystemComputeGeometrySpec"] == "system-core"
assert assigned["opengpu.system.GpuSystemIndirectComputeSpec"] == "system-core"
assert assigned["opengpu.system.GpuSystemIndirectTranslationResetSpec"] == "system-core"
assert assigned["opengpu.system.GpuSystemImageSpec"] == "system-core"
assert assigned["opengpu.system.GpuSystemFragmentBuffersSpec"] == "system-core"
assert assigned["opengpu.system.GpuSystemStorageElaborationSpec"] == "system-core"
assert assigned["opengpu.system.GpuSystemStorageSpec"] == "system-core"
assert assigned["opengpu.system.GpuSystemComputeUniformSpec"] == "system-core"
assert assigned["opengpu.system.GpuSystemSharedGeometrySpec"] == "system-core"
assert "opengpu.graphics.NativeShaderTextureUnitSpec" in assigned
assert "opengpu.graphics.NativeShaderTextureQualificationSpec" in local_only
assert assigned["opengpu.system.GeometrySharedCuSchedulerSpec"] == "system-core"
assert assigned["opengpu.system.IsolineGeometryCuExecutorSpec"] == "system-core"
assert assigned["opengpu.system.TessellationQuadCuEvaluatorSpec"] == "system-core"
assert assigned["opengpu.system.TessellationUniformAbiSpec"] == "system-core"
assert assigned["opengpu.system.TessellationUniformCuServiceSpec"] == "system-core"
assert assigned["opengpu.system.TessellationQuadPatchCuEvaluationSpec"] == "system-core"
assert assigned["opengpu.system.ControlledIsolineSharedCuViewportAdmissionSpec"] == "system-core"
assert "opengpu.system.ControlledIsolineSharedCuViewportQualificationSpec" in local_only
assert assigned["opengpu.system.ControlledIsolineWindowBinAdmissionSpec"] == "system-core"
assert "opengpu.system.ControlledIsolineWindowBinPassSpec" in local_only
assert assigned["opengpu.system.ControlledIsolineSharedCuClipAdmissionSpec"] == "system-core"
assert "opengpu.system.ControlledIsolineSharedCuClipQualificationSpec" in local_only
assert assigned["opengpu.system.ControlledIsolineSharedCuRendererAdmissionSpec"] == "system-core"
assert "opengpu.system.ControlledIsolineSharedCuRendererQualificationSpec" in local_only
assert assigned["opengpu.system.IsolinePatchSharedCuAdmissionSpec"] == "system-core"
assert "opengpu.system.IsolinePatchSharedCuQualificationSpec" in local_only
assert "opengpu.system.IsolineGeometryCuQualificationSpec" in local_only
assert "opengpu.graphics.tessellation.TessellationSystemQuadInputImageSharedSpec" in local_only
assert "opengpu.graphics.tessellation.TessellationSystemQuadImageSharedSystemSpec" in local_only
assert "opengpu.system.TessellationSystemQuadFeedbackSpec" in local_only
assert "opengpu.system.TessellationSystemQuadBinPassSpec" in local_only
assert "opengpu.system.TessellationSystemQuadViewportSpec" in local_only
assert "opengpu.system.TessellationCuQuadSharedEvaluatorSpec" in local_only
assert "opengpu.system.TessellationQuadCuQualificationSpec" in local_only
assert "opengpu.system.TessellationQuadPatchCuQualificationSpec" in local_only
for name in ("IsolineGeometryCuRendererSpec", "IsolineGeometryCuClipSpec", "IsolineGeometryCuViewportSpec"):
    suite = "opengpu.system." + name
    if suite in all_specs:
        assert assigned[suite] == "system-core"
assert assigned["opengpu.system.GeometryPrimitivePipelineSpec"] == "system-core"
assert assigned["opengpu.system.TessellationGeometryPipelineControlSpec"] == "system-core"
assert assigned["opengpu.system.TessellationGeometryPatchDispatchSpec"] == "system-core"
assert assigned["opengpu.system.TessellationJointGeometryNativeControllerSpec"] == "system-core"
for name in ("TessellationJointIsolineGeometryParentSpec", "TessellationJointTriangleGeometryParentSpec",
             "TessellationJointQuadGeometryParentSpec"):
    assert assigned["opengpu.system." + name] == "system-core"
assert assigned["opengpu.system.TessellationJointThreeDomainGeometrySpec"] == "system-core"
assert assigned["opengpu.system.TessellationJointGeometryRangeInvalidationGateSpec"] == "system-core"
assert assigned["opengpu.system.TessellationGeometryVertexRangeControlSpec"] == "system-core"
assert assigned["opengpu.system.TessellationGeometryVertexTypedRangeTagSpec"] == "system-core"
assert assigned["opengpu.system.NativeGeometryPrimitivePipelineSpec"] == "system-core"
assert assigned["opengpu.system.NativeGeometrySharedCuSpec"] == "system-core"
assert assigned["opengpu.system.NativeGeometryVertexPipelineSpec"] == "system-core"
assert assigned["opengpu.system.NativeGeometryVertexViewportPipelineSpec"] == "system-core"
assert assigned["opengpu.graphics.NativeGeometryVertexBinPipelineSpec"].startswith("graphics-")
assert assigned["opengpu.graphics.TypedLayeredImageAdmissionSpec"].startswith("graphics-")
assert assigned["opengpu.graphics.LayeredWindowPrimitiveReplaySpec"].startswith("graphics-")
assert assigned["opengpu.graphics.LayeredTypedReplayTileImagePipelineSpec"].startswith("graphics-")
assert assigned["opengpu.graphics.LayeredTileChainSchedulerSpec"].startswith("graphics-")
assert assigned["opengpu.graphics.NativeLayeredCompletionWriterSpec"].startswith("graphics-")
assert assigned["opengpu.graphics.NativeLayeredGraphicsJobReaderSpec"].startswith("graphics-")
assert assigned["opengpu.system.GeometrySharedShaderClientSpec"] == "system-core"
assert assigned["opengpu.system.GeometryPrimitiveClipClientSpec"] == "system-core"
assert assigned["opengpu.system.GeometryPrimitiveViewportClientSpec"] == "system-core"
assert "opengpu.graphics.GeometryFragmentPipelineSpec" in local_only
assert "opengpu.graphics.GeometryFragmentDrawPipelineSpec" in local_only
assert "opengpu.graphics.VertexBinPipelineSpec" in local_only
assert "opengpu.graphics.GeometryWindowBinPassSpec" in local_only
assert "opengpu.graphics.GeometryReplayFragmentPipelineSpec" in local_only
assert "opengpu.graphics.ControlledIsolineReplayFragmentPipelineSpec" in local_only
assert "opengpu.graphics.ControlledIsolineWindowBinTypedImageSharedSystemSpec" in local_only
assert "opengpu.graphics.PreparedGeometryFragmentPipelineSpec" in local_only
assert "opengpu.graphics.VertexFragmentPipelineSpec" in local_only
assert "opengpu.graphics.KernelShaderStageSpec" in local_only
assert "opengpu.graphics.VertexFragmentImageAdmissionSpec" in local_only
assert "opengpu.graphics.TypedTileFragmentImageElaborationSpec" in local_only
assert "opengpu.graphics.TypedReplayFragmentImageElaborationSpec" in local_only
assert "opengpu.graphics.TypedReplayTileImagePipelineSpec" in local_only
assert "opengpu.graphics.TypedBinnedFragmentImageElaborationSpec" in local_only
assert "opengpu.graphics.TypedVertexBinImagePipelineSpec" in local_only
assert "opengpu.graphics.TypedGeometryImageQualificationSpec" in local_only
assert "opengpu.graphics.TypedTileImagePipelineSpec" in local_only
assert "opengpu.graphics.TypedTileRenderPipelineSpec" in local_only
assert "opengpu.system.GeometryPrimitiveRasterClientSpec" in local_only
assert assigned["opengpu.system.GeometryRasterAdmissionSpec"] == "system-core"
if (root / "src/test/scala/opengpu/system/ComputeTextureAvailabilitySpec.scala").exists():
    assert assigned["opengpu.system.ComputeTextureAvailabilitySpec"] == "system-core"
for filename, suites in {
    "NativeStructuredSimtHostAxiSpec.scala": (
        "NativeTypedStructuredSimtHostAxiSpec", "NativeBinnedStructuredSimtHostAxiSpec",
        "NativeDefaultStructuredSimtHostAxiSpec"),
    "NativeShaderExecutionHostAxiSpec.scala": (
        "NativeTypedShaderExecutionHostAxiSpec", "NativeBinnedShaderExecutionHostAxiSpec"),
    "NativeShaderRunningResetHostAxiSpec.scala": (
        "NativeTypedShaderRunningResetHostAxiSpec", "NativeBinnedShaderRunningResetHostAxiSpec"),
    "NativeShaderAvailabilityHostAxiSpec.scala": (
        "NativeTypedShaderAvailabilityHostAxiSpec", "NativeBinnedShaderAvailabilityHostAxiSpec"),
}.items():
    if (root / "src/test/scala/opengpu/graphics" / filename).exists():
        for suite in suites:
            assert "opengpu.graphics." + suite in ci_skip
for phantom in (
    "NativeStructuredSimtHostAxiSpec", "NativeShaderExecutionHostAxiSpec",
    "NativeShaderRunningResetHostAxiSpec", "NativeShaderAvailabilityHostAxiSpec",
):
    assert "opengpu.graphics." + phantom not in assigned
assert assigned["opengpu.core.frontend.decode.DecoderSpec"] == "core-b"
assert "opengpu.core.frontend.decode.ScalarDecoderSpec" not in assigned
for suite in ("Fp32CentroidInterpolationSpec", "Fp32DepthResolutionRasterSpec", "PolygonDepthOffsetSpec", "PolygonDepthOffsetRasterSpec", "PolygonDepthResolutionSpec"):
    assert assigned["opengpu.graphics." + suite] in graphics_shards
assert json.loads(shard_cmd("shards-json", "ALL")) == populated_shards
assert json.loads(shard_cmd("shards-json", "NONE")) == []
assert json.loads(shard_cmd("shards-json", "opengpu.graphics.*")) == list(graphics_shards)
assert shard_cmd("flags", "system-rt-32") == "-Dopengpu.simHierarchy=GpuComputeUnit -Dopengpu.simJobs=1 -Dopengpu.simLowMem=1"
assert shard_cmd("flags", "system-rt-narrow") == "-Dopengpu.simHierarchy=GpuComputeUnit -Dopengpu.simJobs=2"
for shard in texture_shards + wide_shards:
    assert shard_cmd("flags", shard) == "-Dopengpu.simHierarchy=GpuComputeUnit -Dopengpu.simJobs=1"
assert shard_cmd("flags", "system-mem") == ""
for shard in graphics_shards:
    assert shard_cmd("flags", shard) == "-Dopengpu.simHierarchy=GpuComputeUnit,Fp32PrimitiveRasterEngine,Rgba8BlendFmaEngine -Dopengpu.simJobs=1 -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1"
for shard in ("system-host", "core-b"):
    assert shard_cmd("flags", shard) == "-Dopengpu.simHierarchy=GpuComputeUnit -Dopengpu.simJobs=1 -Dopengpu.simLowMem=1"
# Keep all concrete suites in a source file on one runner; inherited scenarios
# then reuse the same cached Verilator model rather than compiling it twice.
for name, suites in suites_by_file.items():
    if name.startswith("opengpu.graphics."):
        assert len({assigned[suite] for suite in suites - ci_skip}) <= 1, name
one_suite = "opengpu.graphics.Fp32CentroidInterpolationSpec"
assert json.loads(shard_cmd("shards-json", one_suite)) == [assigned[one_suite]]
graphics_fanout = " ".join(select("src/main/scala/opengpu/graphics/RenderHost.scala"))
scheduled = json.loads(shard_cmd("shards-json", graphics_fanout))
assert set(graphics_shards).issubset(scheduled)
for shard in populated_shards:
    if shard.startswith("system-"):
        assert shard in scheduled, shard
assert json.loads(shard_cmd("shards-json", " ".join(vector_selected))) == [
    "core-b"
]


# Changes to the independent compressed-texture oracle must exercise consumers.
for name in ("decompress-etc.c", "decompress-eac.c", "detex.h", "oracle.c", "UPSTREAM.json"):
    assert select("src/test/resources/opengpu/texture/detex/" + name) == ["opengpu.graphics.*"]

print("Integration test selection: PASS")

# The PR lane is bounded independently of broad integration fan-out.
pr_suites = shard_cmd("pr-suites", "ALL").split()
assert len(pr_suites) == len(set(pr_suites)) == 9
assert {"opengpu.core.frontend.decode.DecoderSpec",
        "opengpu.graphics.TileCommandPassControllerSpec",
        "opengpu.graphics.TextureLaneStartSpec",
        "opengpu.system.AxiStimulusOrderingSpec"} <= set(pr_suites)
assert set(pr_suites) <= all_specs
assert not any("GpuComputeUnit" in suite or "HostAxi" in suite for suite in pr_suites)
assert shard_cmd("pr-suites", "NONE") == ""
assert shard_cmd("pr-suites", "opengpu.core.trap.*").split() == pr_suites
assert set(shard_cmd("pr-suites", "opengpu.graphics.*").split()) == {
    suite for suite in pr_suites if suite.startswith("opengpu.graphics.")
}
for path in ("scripts/ci_pr_suites.txt", ".github/workflows/scala_regression.yml",
             ".github/actions/setup-simulation/action.yml", "scripts/prefetch_scala_bridge.sh"):
    assert select(path) == ["ALL"], path

# A valid early match must survive catalogs larger than the shell pipe buffer.
# Exercise the real selector in isolation; also retain missing-suite rejection.
with tempfile.TemporaryDirectory(prefix="gpu-pr-catalog-") as temporary:
    fixture = Path(temporary)
    (fixture / "scripts").mkdir()
    (fixture / "scripts/ci_local_only_suites.txt").write_text("")
    sources = fixture / "src/test/scala/opengpu/graphics"
    sources.mkdir(parents=True)
    selector = fixture / "scripts/ci_shard_tests.sh"
    shutil.copy2(root / "scripts/ci_shard_tests.sh", selector)
    names = [f"CapacityCatalog{i:05d}Spec" for i in range(2048)]
    assert sum(len("opengpu.graphics.") + len(name) + 1 for name in names) > 65536
    (sources / "CapacityCatalogSpec.scala").write_text(
        "package opengpu.graphics\n"
        + "".join(f"class {name} extends AnyFlatSpec\n" for name in names)
    )
    expected = ["opengpu.graphics." + names[i] for i in (0, -1)]
    catalog = fixture / "scripts/ci_pr_suites.txt"
    catalog.write_text("\n".join(expected) + "\n")
    command = ["bash", str(selector), "pr-suites", "ALL"]
    assert subprocess.check_output(command, text=True).split() == expected
    # A prefix is not an exact catalog entry, and the final line need not end
    # with a newline. Both are checked using the actual shell selector.
    local_catalog = fixture / "scripts/ci_local_only_suites.txt"
    local_catalog.write_text(expected[0] + "Suffix\n")
    assert subprocess.check_output(command, text=True).split() == expected
    local_catalog.write_text(expected[1])
    local = subprocess.run(command, text=True, capture_output=True)
    assert local.returncode != 0 and "Local-only qualification" in local.stderr
    local_catalog.write_text("")
    systems = fixture / "src/test/scala/opengpu/system"
    systems.mkdir(parents=True)
    (systems / "UnknownSpec.scala").write_text(
        "package opengpu.system\nclass UnknownSpec extends AnyFlatSpec\n")
    unknown = subprocess.run(["bash", str(selector), "suites", "system-mem", "ALL"],
                             text=True, capture_output=True)
    assert unknown.returncode != 0 and "not assigned to a CI shard" in unknown.stderr
    local_catalog.unlink()
    absent = subprocess.run(command, text=True, capture_output=True)
    assert absent.returncode != 0 and "Missing local-only qualification catalog" in absent.stderr
    local_catalog.write_text("")
    catalog.write_text("opengpu.graphics.MissingSpec\n")
    missing = subprocess.run(command, text=True, capture_output=True)
    assert missing.returncode != 0 and "MissingSpec" in missing.stderr
    catalog.write_text("\n".join(expected) + "\n")
    (fixture / "scripts/ci_local_only_suites.txt").write_text(expected[0] + "\n")
    local = subprocess.run(command, text=True, capture_output=True)
    assert local.returncode != 0 and "Local-only qualification" in local.stderr

print("Large PR suite catalog selection: PASS")
