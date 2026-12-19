#!/usr/bin/env python3
"""Explicit ESSL310 -> real Mesa/NIR/TGSI -> native function fixture.

Requires a configured Mesa build with matching native static objects. This does
not build Mesa, mutate its source/build or expose a GL API. CPU-only by
default; explicit graphics owner IPC can wait for an external real DUT.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shlex
import subprocess
from apply_mesa_uniform_index_patch import AFTER as CHECKED_NIR_SHA

ROOT = Path(__file__).resolve().parents[1]


def main(control_flow=False, buffer_resources=False, shared_memory=False, memory_barriers=False,
         storage_atomics=False, texture_namespaces=False, image_ordering=False, atomic_counters=False, shared_publication=False, dma_publication=False, host_execution=False, graphics_uniforms=False, sample_graphics=False, typed_images=False, image_atomics=False, indirect_compute=False, continuous_compute=False):
    if continuous_compute:
        host_execution = shared_memory = buffer_resources = indirect_compute = True
    if indirect_compute:
        buffer_resources = True
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--build", type=Path, required=True, help="new private output directory")
    ap.add_argument("--sanitize", action="store_true")
    if host_execution:
        from compute_owner_cases import (CASES, COUNTER_CASES, counter_parameters, IMAGE_CASES,
            LEGACY_IMAGE_CASES, CONTENDED_IMAGE_CASES, MIXED_ATOMIC_CASES, STORAGE_ATOMIC_CASES,
            STORAGE_PUBLICATION_CASES, IMAGE_PUBLICATION_CASES, TEXTURE_PUBLICATION_CASES,
            COUNTER_PUBLICATION_CASES, SHARED_PUBLICATION_CASES, DMA_PUBLICATION_CASES, P12_SHARED_CASES,
            P12_TEXTURE_CASES, COMPUTE_LOOP_CASES, LOOP_BARRIER_CASE, WORKGROUP_BARRIER_CASES,
            BITFIELD_CASES, CARRY_BORROW_CASE, CHECKED_GATHER_CASES, FP32_CASE, FP32_EDGES_CASE, HALF_PACKING_CASE,
            INTEGER_ABS_SIGN_CASE, INTEGER_MINMAX_CASE, NORMALIZED_PACKING_FORMATS,
            checked_gather_shader)
        from compute_storage_atomic_cases import parameters as storage_parameters
        from compute_storage_publication_cases import parameters as publication_parameters
        from compute_image_publication_cases import parameters as image_publication_parameters
        from compute_texture_publication_cases import parameters as texture_publication_parameters
        from compute_counter_publication_cases import parameters as counter_publication_parameters
        from compute_shared_publication_cases import parameters as shared_publication_parameters
        from compute_dma_publication_cases import parameters as dma_publication_parameters
        from compute_storage_recovery import PHASES as STORAGE_RECOVERY_PHASES
        from compute_storage_publication import PHASES as STORAGE_PUBLICATION_PHASES
        from compute_image_publication import PHASES as IMAGE_PUBLICATION_PHASES
        from compute_texture_publication import PHASES as TEXTURE_PUBLICATION_PHASES
        from compute_counter_publication import PHASES as COUNTER_PUBLICATION_PHASES
        from compute_shared_publication import PHASES as SHARED_PUBLICATION_PHASES
        from compute_dma_publication import PHASES as DMA_PUBLICATION_PHASES
        ap.add_argument('--case', choices=('indirect-pipeline',) if continuous_compute else (*CASES, *CHECKED_GATHER_CASES),
                        default='indirect-pipeline' if continuous_compute else 'shared')
        ap.add_argument('--profile-wire', type=Path, required=True)
        ap.add_argument('--session', type=Path, required=True)
        ap.add_argument('--capture-only', action='store_true', help='explicit CPU capture only; no DUT execution')
        ap.add_argument('--expect-image-source-fault', action='store_true',
                        help='actual external-DUT source-read fault; distinct failed receipt protocol')
        ap.add_argument('--expect-image-permission-fault',choices=('read','write'),
                        help='deny this access in the actual DRM source view after Gallium admission')
        ap.add_argument('--expect-image-reset',choices=('read','write'),
                        help='original Linux abort/reset during an actual delayed R/B response')
        ap.add_argument('--physical-base',type=int,
                        help='private original allocator namespace for continuous DUT recovery')
        ap.add_argument('--capture-counter-matrix', action='store_true',
                        help='CPU only: reuse one build for all original static/dynamic counter recipes')
        ap.add_argument('--capture-image-matrix', action='store_true',
                        help='CPU only: reuse one build for original typed load/store and integer-atomic recipes')
        ap.add_argument('--storage-matrix', action='store_true',
                        help='reuse one guarded producer build for every original contending SSBO atomic source')
        ap.add_argument('--storage-recovery-matrix',action='store_true',
                        help='one original producer build for all read/write-fault and healthy reuse phases')
        ap.add_argument('--storage-accepted-matrix',action='store_true',
                        help='one original producer build for committed-write errors and healthy reuse')
        ap.add_argument('--storage-publication-matrix',action='store_true',
                        help='one original producer build for warm/producer/reload SSBO publication phases')
        ap.add_argument('--image-publication-matrix',action='store_true',
                        help='one original producer build for warm/producer/reload buffer-image publication phases')
        ap.add_argument('--texture-publication-matrix',action='store_true',
                        help='one original producer build for warm/producer/reload buffer-texture publication phases')
        ap.add_argument('--counter-publication-matrix',action='store_true',
                        help='one original producer build for warm/producer/reload atomic-counter publication phases')
        ap.add_argument('--shared-publication-matrix',action='store_true',
                        help='one original producer build for warm/producer/reload shared→SSBO publication phases')
        ap.add_argument('--dma-publication-matrix',action='store_true',
                        help='one original producer build for warm/producer/reload DMA/host-visibility publication phases')
        ap.add_argument('--image-accepted-matrix',action='store_true',
                        help='all original contended image programs after committed-write errors and healthy reuse')
        ap.add_argument('--contended-image-matrix',action='store_true',
                        help='one guarded producer build for all original same-texel atomic image sources')
        ap.add_argument('--mixed-atomic-matrix',action='store_true',
                        help='one guarded producer build for all original same-GEM image/storage atomic sources')
    if sample_graphics:
        ap.add_argument("--profile-wire", type=Path, help="CPU mode's strict OGNP0002 observations; label synthetic fixtures explicitly")
        mode = ap.add_mutually_exclusive_group(required=True)
        mode.add_argument("--cpu-capture-only", action="store_true", help="modeled control peer only; no GPU or live controller")
        mode.add_argument("--prepare-live-producer", action="store_true", help="build only; never start the live producer")
    if graphics_uniforms:
        ap.add_argument("--native-kernel-root", type=Path,
                        help="explicit CPU-only actual native Linux handler/owner source fixture")
    if control_flow or buffer_resources:
        ap.add_argument("--artifacts", type=Path,
                        help="new directory for actual validated submission inputs (CPU only)")
    ap.add_argument("--mesa-nir-lower-io", type=Path,
                    help="privately compile this checked Mesa nir_lower_io.c before libnir")
    ap.add_argument("--mesa-shared-ntt", type=Path,
                    help="exact privately staged shared NTT source (shared fixtures only)")
    if texture_namespaces:
        ap.add_argument("--checked-texture-arrays", action="store_true",
                        help="compile ESSL320 through the production linked compute callbacks and Linux snapshot")
    args = ap.parse_args()
    checked_gather = host_execution and args.case in CHECKED_GATHER_CASES
    checked_arrays = checked_gather or (texture_namespaces and args.checked_texture_arrays)
    linked_compute = checked_arrays or (host_execution and
        args.case in (FP32_CASE, FP32_EDGES_CASE, HALF_PACKING_CASE, *NORMALIZED_PACKING_FORMATS, *BITFIELD_CASES,
                      CARRY_BORROW_CASE, INTEGER_MINMAX_CASE, INTEGER_ABS_SIGN_CASE))
    texture_namespaces = texture_namespaces or checked_gather
    if host_execution and args.image_accepted_matrix:
        if (args.case!=CONTENDED_IMAGE_CASES[0] or args.capture_only or args.capture_counter_matrix or
            args.capture_image_matrix or args.storage_matrix or args.storage_recovery_matrix or args.storage_accepted_matrix or
            args.storage_publication_matrix or args.image_publication_matrix or args.texture_publication_matrix or args.counter_publication_matrix or args.shared_publication_matrix or args.dma_publication_matrix or
            args.contended_image_matrix or args.mixed_atomic_matrix or continuous_compute or
            args.expect_image_source_fault or args.expect_image_permission_fault or args.expect_image_reset or
            args.physical_base is not None):
            ap.error('--image-accepted-matrix requires its distinct original live image sequence')
        from compute_image_accepted_recovery import PHASES as STORAGE_RECOVERY_PHASES
    if host_execution and args.storage_accepted_matrix:
        if (args.case!=STORAGE_ATOMIC_CASES[0] or args.capture_only or args.capture_counter_matrix or
            args.capture_image_matrix or args.storage_matrix or args.storage_recovery_matrix or
            args.storage_publication_matrix or args.image_publication_matrix or args.texture_publication_matrix or args.counter_publication_matrix or args.shared_publication_matrix or args.dma_publication_matrix or
            args.contended_image_matrix or args.mixed_atomic_matrix or continuous_compute or
            args.expect_image_source_fault or args.expect_image_permission_fault or args.expect_image_reset or
            args.physical_base is not None):
            ap.error('--storage-accepted-matrix requires its distinct original live storage sequence')
        from compute_storage_accepted_recovery import PHASES as STORAGE_RECOVERY_PHASES
    if host_execution and args.storage_publication_matrix:
        if (args.case!=STORAGE_PUBLICATION_CASES[0] or args.capture_only or args.capture_counter_matrix or
            args.capture_image_matrix or args.storage_matrix or args.storage_recovery_matrix or
            args.storage_accepted_matrix or args.image_publication_matrix or args.texture_publication_matrix or args.counter_publication_matrix or args.shared_publication_matrix or args.dma_publication_matrix or args.contended_image_matrix or
            args.mixed_atomic_matrix or continuous_compute or args.expect_image_source_fault or
            args.expect_image_permission_fault or args.expect_image_reset or args.physical_base is not None):
            ap.error('--storage-publication-matrix requires its exact warm source and live publication sequence')
        STORAGE_RECOVERY_PHASES = STORAGE_PUBLICATION_PHASES
    if host_execution and args.image_publication_matrix:
        if (args.case!=IMAGE_PUBLICATION_CASES[0] or args.capture_only or args.capture_counter_matrix or
            args.capture_image_matrix or args.storage_matrix or args.storage_recovery_matrix or
            args.storage_accepted_matrix or args.storage_publication_matrix or args.texture_publication_matrix or args.counter_publication_matrix or args.shared_publication_matrix or args.dma_publication_matrix or args.contended_image_matrix or
            args.mixed_atomic_matrix or continuous_compute or args.expect_image_source_fault or
            args.expect_image_permission_fault or args.expect_image_reset or args.physical_base is not None):
            ap.error('--image-publication-matrix requires its exact warm source and live publication sequence')
        STORAGE_RECOVERY_PHASES = IMAGE_PUBLICATION_PHASES
    if host_execution and args.texture_publication_matrix:
        if (args.case!=TEXTURE_PUBLICATION_CASES[0] or args.capture_only or args.capture_counter_matrix or
            args.capture_image_matrix or args.storage_matrix or args.storage_recovery_matrix or
            args.storage_accepted_matrix or args.storage_publication_matrix or args.image_publication_matrix or
            args.counter_publication_matrix or args.shared_publication_matrix or args.dma_publication_matrix or
            args.contended_image_matrix or args.mixed_atomic_matrix or continuous_compute or
            args.expect_image_source_fault or args.expect_image_permission_fault or args.expect_image_reset or
            args.physical_base is not None):
            ap.error('--texture-publication-matrix requires its exact warm source and live publication sequence')
        STORAGE_RECOVERY_PHASES = TEXTURE_PUBLICATION_PHASES
    if host_execution and args.counter_publication_matrix:
        if (args.case!=COUNTER_PUBLICATION_CASES[0] or args.capture_only or args.capture_counter_matrix or
            args.capture_image_matrix or args.storage_matrix or args.storage_recovery_matrix or
            args.storage_accepted_matrix or args.storage_publication_matrix or args.image_publication_matrix or
            args.texture_publication_matrix or args.shared_publication_matrix or args.dma_publication_matrix or
            args.contended_image_matrix or args.mixed_atomic_matrix or continuous_compute or
            args.expect_image_source_fault or args.expect_image_permission_fault or args.expect_image_reset or
            args.physical_base is not None):
            ap.error('--counter-publication-matrix requires its exact warm source and live publication sequence')
        STORAGE_RECOVERY_PHASES = COUNTER_PUBLICATION_PHASES
    if host_execution and args.shared_publication_matrix:
        if (args.case!=SHARED_PUBLICATION_CASES[0] or args.capture_only or args.capture_counter_matrix or
            args.capture_image_matrix or args.storage_matrix or args.storage_recovery_matrix or
            args.storage_accepted_matrix or args.storage_publication_matrix or args.image_publication_matrix or
            args.texture_publication_matrix or args.counter_publication_matrix or args.dma_publication_matrix or
            args.contended_image_matrix or args.mixed_atomic_matrix or continuous_compute or
            args.expect_image_source_fault or args.expect_image_permission_fault or args.expect_image_reset or
            args.physical_base is not None):
            ap.error('--shared-publication-matrix requires its exact warm source and live publication sequence')
        STORAGE_RECOVERY_PHASES = SHARED_PUBLICATION_PHASES
    if host_execution and args.dma_publication_matrix:
        if (args.case!=DMA_PUBLICATION_CASES[0] or args.capture_only or args.capture_counter_matrix or
            args.capture_image_matrix or args.storage_matrix or args.storage_recovery_matrix or
            args.storage_accepted_matrix or args.storage_publication_matrix or args.image_publication_matrix or
            args.texture_publication_matrix or args.counter_publication_matrix or args.shared_publication_matrix or
            args.contended_image_matrix or args.mixed_atomic_matrix or continuous_compute or
            args.expect_image_source_fault or args.expect_image_permission_fault or args.expect_image_reset or
            args.physical_base is not None):
            ap.error('--dma-publication-matrix requires its exact warm source and live publication sequence')
        STORAGE_RECOVERY_PHASES = DMA_PUBLICATION_PHASES
    if host_execution and args.mixed_atomic_matrix and (
            args.case!=MIXED_ATOMIC_CASES[0] or args.capture_counter_matrix or args.capture_image_matrix or
            args.storage_matrix or args.storage_recovery_matrix or args.storage_publication_matrix or
            args.image_publication_matrix or args.texture_publication_matrix or args.counter_publication_matrix or args.shared_publication_matrix or args.dma_publication_matrix or
            args.contended_image_matrix or continuous_compute or
            args.expect_image_source_fault or args.expect_image_permission_fault or args.expect_image_reset or
            args.physical_base is not None):
        ap.error('--mixed-atomic-matrix requires its exact first original source and independent mixed owners')
    if host_execution and args.contended_image_matrix and (
            args.case!=CONTENDED_IMAGE_CASES[0] or args.capture_counter_matrix or args.capture_image_matrix or
            args.storage_matrix or args.storage_recovery_matrix or args.storage_publication_matrix or
            args.image_publication_matrix or args.texture_publication_matrix or args.counter_publication_matrix or args.shared_publication_matrix or args.dma_publication_matrix or
            continuous_compute or
            args.expect_image_source_fault or args.expect_image_permission_fault or args.expect_image_reset or
            args.physical_base is not None):
        ap.error('--contended-image-matrix requires its first original source and an independent image matrix')
    if indirect_compute and args.artifacts:
        ap.error('the CPU indirect fixture does not export original opcode14 DUT captures')
    if host_execution and args.expect_image_source_fault and (
            args.case != 'image-atomic-buffer-r32f' or args.capture_only or
            args.capture_counter_matrix or args.capture_image_matrix or args.expect_image_permission_fault or args.expect_image_reset):
        ap.error('--expect-image-source-fault requires one live image-atomic-buffer-r32f case')
    from compute_owner_protocol import reset_case_supported, recovery_base_supported, permission_case_supported
    if host_execution and args.expect_image_permission_fault is not None and (
            not permission_case_supported(args.case,args.expect_image_permission_fault) or args.capture_only or args.capture_counter_matrix or
            args.capture_image_matrix or args.expect_image_source_fault or args.expect_image_reset):
        ap.error('--expect-image-permission-fault requires one supported live permission variant')
    if host_execution and args.expect_image_reset is not None and (
            not reset_case_supported(args.case,args.expect_image_reset) or args.capture_only or args.capture_counter_matrix or
            args.capture_image_matrix or args.expect_image_source_fault or args.expect_image_permission_fault):
        ap.error('--expect-image-reset requires one supported live recipe and distinct reset receipts')
    if host_execution and args.physical_base is not None and (
            not recovery_base_supported(args.case) or args.capture_only or
            not 0<args.physical_base<=0xfffff000 or args.physical_base%4096):
        ap.error('--physical-base requires one supported live recipe and an aligned RV32 allocation base')
    if host_execution and args.capture_counter_matrix and (not args.capture_only or args.case != 'counter-increment'):
        ap.error('--capture-counter-matrix requires --case counter-increment --capture-only')
    if host_execution and args.capture_image_matrix and (not args.capture_only or args.case != IMAGE_CASES[0] or args.capture_counter_matrix):
        ap.error('--capture-image-matrix requires the first image case and --capture-only')
    if host_execution and args.storage_matrix and (args.case != STORAGE_ATOMIC_CASES[0] or
            args.capture_counter_matrix or args.capture_image_matrix or args.storage_recovery_matrix or continuous_compute):
        ap.error('--storage-matrix requires its first distinct storage-atomic case')
    if host_execution and args.storage_recovery_matrix and (args.case!=STORAGE_ATOMIC_CASES[0] or
            args.capture_only or args.capture_counter_matrix or args.capture_image_matrix or args.storage_matrix or
            args.storage_publication_matrix or args.image_publication_matrix or args.texture_publication_matrix or args.counter_publication_matrix or args.shared_publication_matrix or args.dma_publication_matrix or
            args.expect_image_source_fault or args.expect_image_permission_fault or args.expect_image_reset or
            args.physical_base is not None or continuous_compute):
        ap.error('--storage-recovery-matrix requires the complete original live storage sequence')
    if host_execution and (args.case in COUNTER_CASES or args.case in COUNTER_PUBLICATION_CASES or
            args.counter_publication_matrix):
        atomic_counters = True
    if host_execution and args.case in STORAGE_ATOMIC_CASES:
        storage_atomics = True
    if args.mesa_shared_ntt and not (shared_memory or shared_publication):
        ap.error("--mesa-shared-ntt requires a shared-memory fixture")
    shared_ntt = None
    if args.mesa_shared_ntt:
        from stage_mesa_shared_memory import AFTER
        shared_ntt = args.mesa_shared_ntt.resolve(strict=True)
        if hashlib.sha256(shared_ntt.read_bytes()).hexdigest() != AFTER:
            raise ValueError("exact checked shared NTT postimage required")
    if sample_graphics:
        if not args.native_kernel_root or any(name in os.environ for name in (
                "OPENGPU_NATIVE_HOST_DIRECTORY", "OPENGPU_NATIVE_HOST_PROFILE",
                "OPENGPU_SAMPLE_GRAPHICS_HOST_DIRECTORY", "OPENGPU_SAMPLE_GRAPHICS_HOST_PROFILE")):
            ap.error("sample graphics build requires --native-kernel-root and no live environment")
        if args.cpu_capture_only and not args.profile_wire:
            ap.error("--cpu-capture-only requires --profile-wire")
        if args.prepare_live_producer and args.profile_wire:
            ap.error("--profile-wire is CPU-only; the controller supplies the live profile at execution")
    out = args.build.resolve()
    out.mkdir(parents=True, exist_ok=False)
    native_kernel = args.native_kernel_root.resolve(strict=True) if graphics_uniforms and args.native_kernel_root else None
    active_host = graphics_uniforms and not sample_graphics and bool(os.environ.get("OPENGPU_NATIVE_HOST_DIRECTORY"))
    if active_host != bool(graphics_uniforms and os.environ.get("OPENGPU_NATIVE_HOST_PROFILE")):
        raise SystemExit("active native qualification requires both profile and IPC directory")
    if active_host and not native_kernel:
        raise SystemExit("active native qualification requires the actual --native-kernel-root")
    if native_kernel:
        for relative in ("driver/tests/opengpu_native_submit_fixture.c", "scripts/test_native_submit.py"):
            if not (native_kernel / relative).is_file():
                raise SystemExit("actual native kernel prerequisite missing: " + str(native_kernel / relative))
    mesa = Path(os.environ.get("OPENGPU_MESA_DIR", ROOT / "depends/mesa")).resolve()
    mb = Path(os.environ.get("OPENGPU_MESA_BUILD", ROOT / "depends/mesa-build")).resolve()
    drm = Path(os.environ.get("OPENGPU_DRM_INCLUDE", ROOT / "depends/aarch64-root/include")).resolve()
    if (mesa / "VERSION").read_text().strip() != "22.3.6":
        raise SystemExit("the pinned actual Mesa 22.3.6 source is required")
    checked_source = None
    if not linked_compute or args.mesa_nir_lower_io:
        checked_source = (args.mesa_nir_lower_io or mesa / "src/compiler/nir/nir_lower_io.c").resolve(strict=True)
        if hashlib.sha256(checked_source.read_bytes()).hexdigest() != CHECKED_NIR_SHA:
            raise SystemExit("stage the checked Mesa uniform index patch, or pass its exact private --mesa-nir-lower-io source")
    database = json.loads((mb / "compile_commands.json").read_text())
    cc = shlex.split(os.environ.get("CC", "cc"))
    cxx = shlex.split(os.environ.get("CXX", "c++"))
    commands = []
    san = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"] if args.sanitize else []

    def run(argv, label, env=None, input_text=None):
        argv = list(map(str, argv))
        commands.append({"argv": argv, "cwd": str(out), "label": label})
        (out / "commands.json").write_text(json.dumps(commands, indent=2) + "\n")
        log_path = out / (label + ".log")
        with log_path.open("w") as log:
            try:
                subprocess.run(argv, cwd=out, check=True, stdout=log, stderr=subprocess.STDOUT, env=env,
                               input=input_text, text=input_text is not None)
            except subprocess.CalledProcessError:
                print(log_path.read_text(errors='replace')[-8000:], flush=True)
                raise

    def configured_flags(relative):
        source = mesa / "src" / relative
        matches = [e for e in database if (Path(e["directory"]) / e["file"]).resolve() == source]
        if not matches:
            raise RuntimeError("missing actual configured compile command: " + str(source))
        entry = matches[0]
        raw = entry.get("arguments") or shlex.split(entry["command"])
        flags, skip = [], False
        for flag in raw[1:]:
            if skip:
                skip = False
                continue
            if flag in ("-o", "-MF", "-MQ", "-MT"):
                skip = True
                continue
            if flag in ("-c", "-MD", "-MMD"):
                continue
            if not flag.startswith("-") and (Path(entry["directory"]) / flag).resolve() == source:
                continue
            if flag.startswith("-I") and not Path(flag[2:]).is_absolute():
                flag = "-I" + str((Path(entry["directory"]) / flag[2:]).resolve())
            flags.append(flag)
        return flags

    objects = []
    # Private official compiler scaffold, with a single compiler-profile hook.
    # The product screen keeps CAP_COMPUTE=0/ESSL100. The official standalone
    # context otherwise omits compute combined limits and SSBO binding points.
    standalone = (mesa / "src/compiler/glsl/standalone.cpp").read_text()
    anchor = "   if (options->lower_precision) {"
    assert standalone.count(anchor) == 1
    standalone = standalone.replace(anchor, "   opengpu_frontend_compiler_limits(ctx);\n\n" + anchor)
    standalone = '#include "main/mtypes.h"\nextern void opengpu_frontend_compiler_limits(struct gl_context *);\n' + standalone
    private_standalone = out / "standalone-profile.cpp"
    private_standalone.write_text(standalone)
    official = ["compiler/glsl/standalone.cpp", "compiler/glsl/standalone_scaffolding.cpp",
                "compiler/glsl/ir_builder_print_visitor.cpp", "compiler/glsl/glcpp/pp_standalone_scaffolding.c",
                "mesa/main/extensions_table.c", "mesa/program/prog_parameter.c",
                "mesa/program/symbol_table.c", "mesa/program/dummy_errors.c"]
    for relative in official:
        if control_flow and relative == "mesa/main/extensions_table.c":
            continue  # The selected state tracker already owns this table.
        source = private_standalone if relative.endswith("/standalone.cpp") else mesa / "src" / relative
        obj = out / (relative.replace("/", "_") + ".o")
        compiler = cxx if relative.endswith(".cpp") else cc
        run(compiler + configured_flags(relative) + ["-UNDEBUG"] + san + ["-MMD", "-MF", obj.with_suffix(".d"),
            "-c", source, "-o", obj], "compile-" + obj.stem)
        objects.append(obj)
    # Build the actual parser/callback/lib code with Werror. No parser, code
    # generator or driver body is replaced by the modeled OS/GEM primitives.
    inc = ["-I" + str(p) for p in (ROOT / "userspace/tests", ROOT / "userspace/gallium", ROOT / "userspace",
        ROOT / "driver", drm, mesa / "src/gallium/include", mesa / "src/gallium/auxiliary",
        mesa / "src", mesa / "include")]
    common = ["-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
              "-DHAVE_ENDIAN_H", "-D_POSIX_C_SOURCE=200809L", "-ffunction-sections", "-fdata-sections"]
    if native_kernel:
        inc += ["-I" + str(native_kernel / "driver/tests")]
        import importlib.util
        component_path = native_kernel / ("scripts/test_native_mmio_capture.py" if active_host or sample_graphics else "scripts/test_native_submit.py")
        if not component_path.is_file():
            raise SystemExit("actual native MMIO prerequisite missing: " + str(component_path))
        spec = importlib.util.spec_from_file_location("native_submit_component", component_path)
        component = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(component)
        kernel = out / "native-kernel"
        kernel.mkdir()
        component.write_bodies(kernel)
        extra = ["-I" + str(path) for path in (kernel, native_kernel / "driver", native_kernel / "driver/tests",
            native_kernel / "driver/tests/private_snapshot_stubs", native_kernel / "driver/tests/mmu_stubs",
            native_kernel / "driver/tests/compute_submit_stubs", ROOT / "userspace/tests", ROOT / "userspace")]
        for relative in (("userspace/tests/graphics_sample_kernel.c" if sample_graphics else "userspace/tests/graphics_native_kernel.c"), "userspace/tests/native_graphics_uniform_source.c",
                         "userspace/tests/graphics_sample_owner_ipc.c" if sample_graphics and args.prepare_live_producer else "userspace/tests/graphics_native_owner_ipc.c"):
            source = ROOT / relative
            obj = out / (source.stem + ".o")
            active_flags = ["-DOPENGPU_NATIVE_MMIO=1"] if active_host and source.stem == "graphics_native_kernel" else []
            if sample_graphics and args.prepare_live_producer and source.stem == "graphics_sample_kernel":
                active_flags += ["-DOPENGPU_NATIVE_SAMPLE_GRAPHICS_LIVE=1"]
            run(cc + common + extra + active_flags + (["-Wno-unused-function"] if sample_graphics else []) + san + ["-MMD", "-MF", obj.with_suffix(".d"), "-c", source, "-o", obj],
                "compile-" + source.stem)
            objects.append(obj)
    primitives = ["-D" + name + "=cs_fixture_" + name for name in ("ioctl", "mmap", "munmap", "dup", "close")]
    if host_execution:
        from test_compute_host import write_bodies
        kernel = out / 'kernel'
        kernel.mkdir()
        write_bodies(kernel)
        obj = out / 'actual-compute-kernel.o'
        run(cc + common + san + ['-Wno-unused-function', '-I' + str(ROOT / 'driver/tests/compute_submit_stubs'),
            '-I' + str(ROOT / 'driver/tests/mmu_stubs'), '-I' + str(ROOT / 'driver'), '-I' + str(kernel),
            '-MMD', '-MF', obj.with_suffix('.d'), '-c', ROOT / 'driver/tests/opengpu_compute_host_fixture.c', '-o', obj], 'compile-actual-compute-kernel')
        objects.append(obj)
    elif buffer_resources:
        from test_compute_uniform_flow import write_bodies
        kernel = out / "kernel"
        kernel.mkdir()
        write_bodies(kernel)
        obj = out / "cs_buffer_kernel.o"
        run(cc + common + san + ["-I" + str(ROOT / "driver/tests/compute_submit_stubs"),
            "-I" + str(ROOT / "driver"), "-I" + str(kernel), "-MMD", "-MF", obj.with_suffix(".d"),
            "-c", ROOT / "userspace/tests/cs_buffer_kernel.c", "-o", obj], "compile-cs_buffer_kernel")
        objects.append(obj)
    gpu_units = [
        ("userspace/tests/compute_indirect_frontend.c" if continuous_compute else "userspace/tests/compute_host_frontend.c" if host_execution else "userspace/tests/cs_image_atomic_frontend.c" if image_atomics else "userspace/tests/cs_typed_image_frontend.c" if typed_images else "userspace/tests/graphics_sample_flow.c" if sample_graphics else "userspace/tests/graphics_uniform_flow.c" if graphics_uniforms else "userspace/tests/cs_atomic_frontend.c" if storage_atomics else "userspace/tests/cs_barrier_frontend.c" if memory_barriers else "userspace/tests/cs_shared_frontend.c" if shared_memory else "userspace/tests/cs_buffer_flow.c" if buffer_resources else
         "userspace/tests/cs_control_flow.c" if control_flow else "userspace/tests/cs_uniform_flow.c",
         ["-DOPENGPU_CS_INDIRECT"] if indirect_compute else
         ["-DOPENGPU_CS_TEXTURE_NAMESPACE"] if texture_namespaces else
         ["-DOPENGPU_CS_IMAGE_ORDERING"] if image_ordering else
         ["-DOPENGPU_CS_ATOMIC_COUNTER"] if atomic_counters else
         ["-DOPENGPU_CS_SHARED_PUBLICATION"] if shared_publication else []),
        ("userspace/tests/cs_graphics_unused_stubs.c", ["-DOPENGPU_CS_REAL_MESA_FORMATS"]),
        ("userspace/gallium/opengpu_context.c", ["-Wno-sign-compare"]),
        ("userspace/gallium/opengpu_screen.c", []),
        ("userspace/gallium/opengpu_cs_emit.c", []),
        ("userspace/gallium/opengpu_fs_emit.c", []),
        ("userspace/gallium/opengpu_vs_emit.c", []),
        ("userspace/pipe_opengpu.c", primitives), ("userspace/opengpu.c", primitives)]
    if linked_compute:
        from test_native_five import GEOMETRY_UNITS
        compiled = {relative for relative, _ in gpu_units}
        gpu_units.extend((relative, []) for relative in GEOMETRY_UNITS
                         if relative not in compiled and not relative.startswith(("userspace/tests/", "scripts/")))
        inc += ["-I" + str(mesa / "src/compiler/nir"), "-I" + str(mb / "src/compiler/nir")]
    for relative, extra in gpu_units:
        if (graphics_uniforms or typed_images or image_atomics or linked_compute) and relative == "userspace/tests/cs_graphics_unused_stubs.c":
            continue  # These compiler paths link actual Mesa format/surface helpers.
        if native_kernel and relative in ("userspace/tests/graphics_uniform_flow.c", "userspace/tests/graphics_sample_flow.c"):
            extra = extra + ["-DOPENGPU_CS_NATIVE_KERNEL"] + (["-Wno-unused-function"] if sample_graphics else []) + (["-DOPENGPU_NATIVE_MMIO=1"] if active_host else [])
            if sample_graphics and args.prepare_live_producer:
                extra += ["-DOPENGPU_NATIVE_SAMPLE_GRAPHICS_LIVE=1"]
        source = ROOT / relative
        obj = out / (source.stem + ".o")
        compiler, flags = cc, common
        if linked_compute:
            extra = extra + ["-DOPENGPU_GALLIUM_JOINT_GEOMETRY=1", "-DOPENGPU_CS_NATIVE_LAYOUT",
                             "-DOPENGPU_CS_REAL_MESA_UPLOAD", "-DOPENGPU_CS_REAL_MESA_SURFACES",
                             "-Wno-unused-function", "-Wno-sign-compare"]
            if source.suffix == ".cpp":
                compiler = cxx
                flags = configured_flags("compiler/glsl/standalone.cpp") + [f for f in common if f != "-std=c11"]
            elif source.name == "opengpu_native_five_stage.c":
                flags = configured_flags("compiler/nir/nir_lower_io.c") + common
        run(compiler + flags + inc + extra + san + ["-MMD", "-MF", obj.with_suffix(".d"), "-c", source, "-o", obj],
            "compile-" + source.stem)
        objects.append(obj)
    if host_execution and not linked_compute:
        obj = out / 'compute_host_gallium_stubs.o'
        run(cc + common + inc + san + ['-MMD', '-MF', obj.with_suffix('.d'), '-c', ROOT / 'userspace/tests/compute_host_gallium_stubs.c', '-o', obj], 'compile-compute-host-stubs')
        objects.append(obj)
    if graphics_uniforms:
        for relative in ("userspace/gallium/opengpu_native_uniform_emit.c",
                         "userspace/gallium/opengpu_native_fragment_v2.c",
                         "userspace/gallium/opengpu_native_graphics.c",
                         "userspace/gallium/opengpu_native_draw.c",
                         "userspace/opengpu_native_runtime.c", "driver/opengpu_native_frame.c") + (("userspace/gallium/opengpu_native_sample_program.c", "userspace/opengpu_native_sample_graphics.c",
                          "userspace/gallium/opengpu_native_fs_emit.c",
                          "userspace/gallium/opengpu_native_graphics_v2.c", "userspace/gallium/opengpu_native_draw_v2.c") if sample_graphics else ()):
            source = ROOT / relative
            obj = out / (source.stem + ".o")
            run(cc + common + inc + san + ["-MMD", "-MF", obj.with_suffix(".d"), "-c", source, "-o", obj],
                "compile-" + source.stem)
            objects.append(obj)
    frontends = [("cs_glsl_frontend", "graphics_uniform_frontend" if graphics_uniforms else "cs_glsl_frontend")]
    if control_flow:
        frontends.append(("cs_control_flow_mesa_caps", "cs_control_flow_mesa_caps"))
    for unit, frontend in frontends:
        obj = out / (unit + ".o")
        run(cxx + configured_flags("compiler/glsl/standalone.cpp") + ["-UNDEBUG", "-Wall", "-Wextra", "-Werror",
            "-Wno-unused-parameter", "-I" + str(mesa / "src/compiler/nir"), "-I" + str(mb / "src/compiler/nir")] +
            inc + san + ["-MMD", "-MF", obj.with_suffix(".d"), "-c", ROOT / "userspace/tests" / (frontend + ".cpp"),
                         "-o", obj], "compile-" + unit)
        objects.append(obj)
    if checked_source:
        obj = out / "checked-nir-lower-io.o"
        run(cc + configured_flags("compiler/nir/nir_lower_io.c") + ["-UNDEBUG"] + san +
            ["-MMD", "-MF", obj.with_suffix(".d"), "-c", checked_source, "-o", obj],
            "compile-checked-nir-lower-io")
        objects.append(obj)
    # One actual state-tracker object, not libmesa's duplicate standalone glue.
    state_tracker = mb / "src/mesa/libmesa.a.p/state_tracker_st_atom_constbuf.c.o"
    if not state_tracker.is_file():
        raise RuntimeError("actual st_bind_cs_ubos object is required")
    objects.append(state_tracker)
    storage_tracker = mb / "src/mesa/libmesa.a.p/state_tracker_st_atom_storagebuf.c.o"
    if not storage_tracker.is_file():
        raise RuntimeError("actual st_bind_cs_ssbos object is required")
    objects.append(storage_tracker)
    if atomic_counters or host_execution or indirect_compute or checked_arrays:
        atomic_tracker = mb / "src/mesa/libmesa.a.p/state_tracker_st_atom_atomicbuf.c.o"
        if not atomic_tracker.is_file():
            raise RuntimeError("actual st_bind_hw_atomic_buffers object is required")
        objects.append(atomic_tracker)
    libraries = [mb / p for p in ("src/compiler/glsl/libglsl.a", "src/compiler/nir/libnir.a", "src/compiler/libcompiler.a",
        "src/compiler/glsl/glcpp/libglcpp.a", "src/gallium/auxiliary/libgallium.a", "src/util/libmesa_util.a",
        "src/util/format/libmesa_format.a", "src/c11/impl/libmesa_util_c11.a")]
    if texture_namespaces:
        # Actual mapping, buffer-view creation/cache/refcounts and format
        # conversion. A relocatable GC link selects their reachable sections
        # before archive resolution, avoiding unrelated full-context graphics
        # dependencies. The original Mesa objects remain untouched.
        texture_objects = [mb / ("src/mesa/libmesa.a.p/state_tracker_" + unit + ".c.o")
                           for unit in ("st_atom_texture", "st_sampler_view", "st_format",
                                        "st_context", "st_cb_texture")]
        texture_objects.append(mb / "src/mesa/libmesa.a.p/main_formats.c.o")
        for obj in texture_objects:
            if not obj.is_file():
                raise RuntimeError("actual Mesa texture state tracker object required: " + str(obj))
        selected = out / "actual-texture-state-tracker.o"
        run(cc + ["-r", "-nostdlib", "-Wl,--gc-sections", "-Wl,-u,st_update_compute_textures",
            "-Wl,-u,st_delete_texture_sampler_views", "-Wl,--wrap=st_finalize_texture",
            "-Wl,--wrap=st_get_texture_sampler_view_from_stobj"] + texture_objects +
            ["-o", selected], "select-actual-texture-state-tracker")
        objects.append(selected)
    if control_flow:
        # Select the DRI version-query path before resolving the standalone
        # compiler's libraries. Full GL context objects need a separate fixture.
        versions = out / "actual-mesa-versions.o"
        run(cc + ["-r", "-nostdlib", "-Wl,--gc-sections", "-Wl,-u,st_api_query_versions",
                  "-Wl,-u,_mesa_make_extension_string", mb / "src/mesa/libmesa.a", "-o", versions], "select-actual-mesa-versions")
        objects.append(versions)
    if not all(p.is_file() for p in libraries):
        raise RuntimeError("configured real Mesa static libraries required")
    if shared_memory or shared_publication:
        from stage_mesa_shared_memory import stage
        source = shared_ntt or stage(mesa, out / "private-mesa-source")
        obj = out / "nir_nir_to_tgsi.c.o"
        run(cc + configured_flags("gallium/auxiliary/nir/nir_to_tgsi.c") + ["-UNDEBUG"] + san +
            ["-MMD", "-MF", obj.with_suffix(".d"), "-c", source, "-o", obj], "compile-shared-NTT")
        archive = out / "libgallium.a"
        run(["ar", "-M"], "copy-gallium-archive",
            input_text="create %s\naddlib %s\nsave\nend\n" % (archive, libraries[4]))
        run(["ar", "r", archive, obj], "replace-only-shared-NTT")
        libraries[4] = archive
    binary = out / ("compute_host_frontend" if host_execution else "cs_image_atomic_frontend" if image_atomics else "cs_typed_image_frontend" if typed_images else "cs_atomic_frontend" if storage_atomics else "cs_barrier_frontend" if memory_barriers else "cs_shared_frontend" if shared_memory else "cs_buffer_flow" if buffer_resources else "cs_control_flow" if control_flow else "cs_uniform_flow")
    namespace_link = (["-Wl,--wrap=st_finalize_texture",
                       "-Wl,--wrap=st_get_texture_sampler_view_from_stobj"] if texture_namespaces else [])
    run(cxx + san + namespace_link + ["-Wl,--gc-sections", "-Wl,-t,-t", "-Wl,-Map=" + str(out / "link.map")] + objects +
        ["-Wl,--start-group"] + libraries + ["-Wl,--end-group"] +
        shlex.split(os.environ.get("OPENGPU_MESA_LINK_LIBS", "-lz -lexpat")) +
        ["-ldl", "-lm", "-pthread", "-o", binary], "link")
    sources = out / "glsl"
    sources.mkdir()
    if continuous_compute:
        from compute_indirect_sources import write_sources
        write_sources(sources)
    elif host_execution and args.case == 'indirect-draw-args':
        shader = 'indirect-draw-args.comp'
        (sources / shader).write_bytes((ROOT / 'userspace/tests/native_sample_essl' / shader).read_bytes())
    elif host_execution and (args.case in STORAGE_PUBLICATION_CASES or args.storage_publication_matrix):
        from compute_storage_publication_cases import write_sources
        write_sources(sources)
    elif host_execution and (args.case in IMAGE_PUBLICATION_CASES or args.image_publication_matrix):
        from compute_image_publication_cases import write_sources
        write_sources(sources)
    elif host_execution and (args.case in COUNTER_PUBLICATION_CASES or args.counter_publication_matrix):
        from compute_counter_publication_cases import write_sources
        write_sources(sources)
    elif host_execution and (args.case in SHARED_PUBLICATION_CASES or args.shared_publication_matrix):
        from compute_shared_publication_cases import write_sources
    elif host_execution and (args.case in DMA_PUBLICATION_CASES or args.dma_publication_matrix):
        from compute_dma_publication_cases import write_sources
        write_sources(sources)
    elif host_execution and (args.case in TEXTURE_PUBLICATION_CASES or args.texture_publication_matrix):
        from compute_texture_publication_cases import write_sources
        write_sources(sources)
    elif host_execution and args.case in STORAGE_ATOMIC_CASES:
        from compute_storage_atomic_cases import write_sources
        write_sources(sources)
    elif host_execution and args.case in MIXED_ATOMIC_CASES:
        from compute_mixed_atomic_cases import write_sources
        write_sources(sources)
    elif host_execution and args.case in CONTENDED_IMAGE_CASES:
        from compute_contended_image_cases import write_sources
        write_sources(sources)
    elif host_execution and args.case in IMAGE_CASES:
        from compute_image_cases import write_sources
        write_sources(sources)
    elif image_atomics:
        from test_gallium_image_atomics import write_sources
        write_sources(sources)
    elif typed_images:
        from test_gallium_typed_images import write_sources
        write_sources(sources)
    elif graphics_uniforms:
        from test_gallium_graphics_uniforms import write_sources
        write_sources(sources)
        if sample_graphics:
            names = ('sample-qualifier.vert', 'minimum-sample-rate.frag')
            if args.cpu_capture_only:
                names += ('sample-qualifier.frag', 'sample-qualifier-mixed.frag',
                          'sample-qualifier-uniform.frag', 'pixel-sample-mask.frag',
                          'explicit-centroid.frag', 'explicit-centroid-conflict.frag', 'explicit-sample-offset.frag')
            for name in names:
                (sources / name).write_bytes((ROOT / 'userspace/tests/native_sample_essl' / name).read_bytes())
    elif indirect_compute:
        from test_gallium_compute_indirect import write_sources
        write_sources(sources)
    elif shared_publication:
        from test_gallium_shared_publication import write_sources
        write_sources(sources)
    elif image_ordering:
        from test_gallium_image_ordering import write_sources
        write_sources(sources)
    elif atomic_counters:
        from test_gallium_atomic_counter import write_sources
        write_sources(sources)
    elif texture_namespaces:
        from test_gallium_texture_namespace import write_sources
        write_sources(sources, checked_arrays)
    elif storage_atomics:
        from test_gallium_compute_atomics import write_sources
        write_sources(sources)
    elif memory_barriers:
        from test_gallium_compute_barriers import write_sources
        write_sources(sources)
    elif host_execution and args.case in P12_SHARED_CASES:
        from test_gallium_shared_publication import write_sources
        write_sources(sources)
    elif host_execution and args.case in P12_TEXTURE_CASES:
        from test_gallium_shared_publication import write_sources
        write_sources(sources)
    elif host_execution and args.case == LOOP_BARRIER_CASE:
        from test_gallium_compute_barriers import write_sources
        write_sources(sources)
    elif host_execution and args.case in WORKGROUP_BARRIER_CASES:
        from test_gallium_compute_shared import write_workgroup_barrier_sources
        write_workgroup_barrier_sources(sources)
    elif host_execution and args.case in COMPUTE_LOOP_CASES:
        from test_gallium_compute_control_flow import write_sources
        write_sources(sources)
    elif host_execution and args.case == FP32_CASE:
        from test_gallium_compute_control_flow import write_fp32_source
        write_fp32_source(sources)
    elif host_execution and args.case == FP32_EDGES_CASE:
        from test_gallium_compute_control_flow import write_fp32_edges_source
        write_fp32_edges_source(sources)
    elif host_execution and args.case == HALF_PACKING_CASE:
        from test_gallium_compute_control_flow import write_half_packing_source
        write_half_packing_source(sources)
    elif host_execution and args.case in NORMALIZED_PACKING_FORMATS:
        from test_gallium_compute_control_flow import write_normalized_packing_sources
        write_normalized_packing_sources(sources)
    elif host_execution and args.case in BITFIELD_CASES:
        from test_gallium_compute_control_flow import write_bitfield_sources
        write_bitfield_sources(sources)
    elif host_execution and args.case == CARRY_BORROW_CASE:
        from test_gallium_compute_control_flow import write_carry_borrow_source
        write_carry_borrow_source(sources)
    elif host_execution and args.case == INTEGER_MINMAX_CASE:
        from test_gallium_compute_control_flow import write_integer_minmax_source
        write_integer_minmax_source(sources)
    elif host_execution and args.case == INTEGER_ABS_SIGN_CASE:
        from test_gallium_compute_control_flow import write_integer_abs_sign_source
        write_integer_abs_sign_source(sources)
    elif shared_memory and not (host_execution and args.case == 'uniforms'):
        from test_gallium_compute_shared import write_sources
        write_sources(sources)
    elif buffer_resources:
        from test_gallium_buffer_flow import write_sources
        write_sources(sources)
    elif control_flow:
        from test_gallium_compute_control_flow import write_sources
        write_sources(sources)
    else:
        for name, local in (("full128", (8, 4, 4)), ("full125", (5, 5, 5)), ("old-profile", (8, 4, 4))):
            glsl = "#version 310 es\nprecision highp int;\nlayout(local_size_x=%d,local_size_y=%d,local_size_z=%d) in;\n" % local
            glsl += "uniform uvec4 defaults[256];\n"
            glsl += "".join("layout(std140,binding=%d) uniform Block%d { uvec4 v[1024]; } b%d;\n" % (24+i, i, i) for i in range(12))
            glsl += "".join("layout(std430,binding=%d) buffer Output%d { uint v[]; } o%d;\n" % (i, i, i) for i in range(4))
            glsl += "void main() { uint a=defaults[0].z ^ defaults[255].w;\n"
            glsl += "".join("a = a * 33u ^ b%d.v[0].x ^ b%d.v[1023].w;\n" % (i, i) for i in range(12))
            glsl += "uint index=gl_WorkGroupID.x * %du + gl_LocalInvocationIndex;\n" % (local[0]*local[1]*local[2])
            glsl += "".join("o%d.v[index]=a ^ index ^ %du;\n" % (i, i*0x10203) for i in range(4)) + "}\n"
            (sources / (name + ".comp")).write_text(glsl)
        prefix = "#version 310 es\nprecision highp int;\nlayout(local_size_x=8,local_size_y=4,local_size_z=4) in;\nlayout(std430,binding=0) buffer Output { uint v[]; } o;\n"
        (sources / "dynamic-array.comp").write_text(prefix + "uniform uvec4 defaults[256];\nvoid main(){o.v[gl_LocalInvocationIndex]=defaults[defaults[0].x].y;}\n")
        dynamic_prefix = "#version 310 es\nprecision highp int;\nlayout(local_size_x=8,local_size_y=4,local_size_z=4) in;\nuniform uvec4 defaults[256];\n"
        dynamic_prefix += "".join("layout(std430,binding=%d) buffer Output%d {uint v[];} o%d;\n" % (i,i,i) for i in range(4))
        dynamic_cases = {
            "default": ("", "defaults[o0.v[id]].y"),
            "block": ("layout(std140,binding=35) uniform Block {uvec4 v[1024];} b;\n", "b.v[o0.v[id]].y"),
            "masked": ("layout(std140,binding=35) uniform Block {uvec4 v[1024];} b;\n", "b.v[o0.v[id] & 1023u].y"),
            "nested": ("layout(std140,binding=35) uniform Block {uvec4 v[16][64];} b;\n", "b.v[o0.v[id]][o1.v[id]].z"),
            "base": ("layout(std140,binding=35) uniform Block {uvec4 pad[3];uvec4 v[1021];} b;\n", "b.v[o0.v[id]].w"),
            "signed": ("layout(std140,binding=35) uniform Block {uvec4 v[1024];} b;\n", "b.v[int(o0.v[id])].y"),
            "default-nested": ("", "defaults[o0.v[id]][o1.v[id]].z"),
            "default-masked": ("", "defaults[o0.v[id] & 255u].w"),
        }
        for name,(block,expr) in dynamic_cases.items():
            text = dynamic_prefix + block + "void main(){uint id=gl_LocalInvocationIndex;uint a=(" + expr + ") ^ defaults[255].w;"
            text += "".join("o%d.v[id]=a ^ %du;" % (i,i*0x10203) for i in range(4)) + "}\n"
            if name == "default-nested":
                text = text.replace("defaults[256]", "defaults[4][64]").replace("defaults[255].w", "defaults[3][63].w")
            (sources / ("index-" + name + ".comp")).write_text(text)
        (sources / "dynamic-block.comp").write_text(prefix + "uniform uint which;\nlayout(std140,binding=0) uniform Block {uvec4 v;} b[2];\nvoid main(){o.v[gl_LocalInvocationIndex]=b[which & 1u].v.x;}\n")
        full = (sources / "full128.comp").read_text()
        (sources / "too-many-defaults.comp").write_text(full.replace("defaults[256]", "defaults[257]").replace("defaults[255].w", "defaults[256].w"))
        (sources / "too-many-blocks.comp").write_text(full.replace("void main()", "layout(std140,binding=23) uniform Block12 {uvec4 v[1024];} b12;\nvoid main()").replace("uint index=", "a=a*33u ^ b12.v[0].x ^ b12.v[1023].w;\nuint index="))
        (sources / "too-large-block.comp").write_text(full.replace("Block0 { uvec4 v[1024]", "Block0 { uvec4 v[1025]").replace("b0.v[1023]", "b0.v[1024]"))
        body = "".join("a=a*33u ^ b%d.v[0].x ^ b%d.v[1023].w;\n" % (i, i) for i in range(12))
        (sources / "too-many-words.comp").write_text(full.replace("uint index=", body * 2 + "uint index="))
        swizzle = "#version 310 es\nprecision highp int;\nlayout(local_size_x=8,local_size_y=4,local_size_z=4) in;\nuniform uvec4 defaults;\nlayout(std140,binding=35) uniform Block {uvec4 v;} b;\n"
        swizzle += "".join("layout(std430,binding=%d) buffer Output%d {uint v[];} o%d;\n" % (i, i, i) for i in range(4))
        swizzle += "void main(){uvec4 v=defaults.wzyx ^ b.v;uint index=gl_LocalInvocationIndex;"
        swizzle += "".join("o%d.v[index]=v.%s;" % (i, "xyzw"[i]) for i in range(4)) + "}\n"
        (sources / "swizzles.comp").write_text(swizzle)
    if sample_graphics and args.prepare_live_producer:
        if not binary.is_file() or not all((sources/name).is_file() for name in ("full.vert", "full.frag")):
            raise RuntimeError("complete live producer binary and original ESSL sources required")
        print("Actual Mesa/Linux ordinary112 producer BUILT, execution=false: " + str(out))
        return
    env = os.environ.copy()
    env.pop("OPENGPU_COMPUTE_ARTIFACTS", None)
    env.pop("OPENGPU_CF_ARTIFACTS", None)
    env.pop("OPENGPU_BUFFER_ARTIFACTS", None)
    if shared_publication:
        env["OPENGPU_SHARED_PUBLICATION_QUALIFICATION"] = "1"
    if image_ordering:
        env["OPENGPU_IMAGE_ORDERING_QUALIFICATION"] = "1"
    if indirect_compute:
        env["OPENGPU_INDIRECT_COMPUTE_QUALIFICATION"] = "1"
    if atomic_counters:
        env["OPENGPU_ATOMIC_COUNTER_QUALIFICATION"] = "1"
    if texture_namespaces:
        env["OPENGPU_TEXTURE_NAMESPACE_QUALIFICATION"] = "1"
    if linked_compute:
        env["OPENGPU_CHECKED_TEXTURE_ARRAY_QUALIFICATION"] = "1"
    artifacts = args.artifacts.resolve() if (control_flow or buffer_resources) and args.artifacts else None
    if artifacts:
        artifacts.mkdir(parents=True, exist_ok=False)
        env["OPENGPU_BUFFER_ARTIFACTS" if buffer_resources else "OPENGPU_CF_ARTIFACTS"] = str(artifacts)
    if args.sanitize:
        # Existing Mesa objects are not sanitizer-instrumented and retain
        # process-global compiler singletons. Check new code for ASan/UBSan.
        env["ASAN_OPTIONS"] = "detect_leaks=0:abort_on_error=1"
        env["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
    if host_execution:
        args.session.mkdir(parents=True, exist_ok=True)
        matrix=args.capture_counter_matrix or args.capture_image_matrix or args.storage_matrix or args.contended_image_matrix or args.mixed_atomic_matrix
        cases=(MIXED_ATOMIC_CASES if args.mixed_atomic_matrix else CONTENDED_IMAGE_CASES if args.contended_image_matrix else STORAGE_ATOMIC_CASES if args.storage_matrix else
               COUNTER_CASES if args.capture_counter_matrix else LEGACY_IMAGE_CASES if args.capture_image_matrix else (args.case,))
        entries=([(stage['case'],args.session/('round-'+str(stage['index'])),stage)
                  for stage in STORAGE_RECOVERY_PHASES] if args.storage_recovery_matrix or args.storage_accepted_matrix or args.image_accepted_matrix or args.storage_publication_matrix or args.image_publication_matrix or args.texture_publication_matrix or args.counter_publication_matrix or args.shared_publication_matrix or args.dma_publication_matrix else
                 [(case,args.session/case if matrix else args.session,None) for case in cases])
        for case,session,stage in entries:
            if matrix or stage is not None:session.mkdir(exist_ok=False)
            source=('' if continuous_compute else checked_gather_shader(case) if case in CHECKED_GATHER_CASES else
                    'full128.comp' if case=='uniforms' else 'full.comp' if case=='shared' else
                    counter_parameters(case)['source'] if case in COUNTER_CASES else
                    shared_publication_parameters(case)['source'] if case in SHARED_PUBLICATION_CASES else
                    dma_publication_parameters(case)['source'] if case in DMA_PUBLICATION_CASES else
                    counter_publication_parameters(case)['source'] if case in COUNTER_PUBLICATION_CASES else
                    texture_publication_parameters(case)['source'] if case in TEXTURE_PUBLICATION_CASES else
                    image_publication_parameters(case)['source'] if case in IMAGE_PUBLICATION_CASES else
                    publication_parameters(case)['source'] if case in STORAGE_PUBLICATION_CASES else
                    storage_parameters(case)['source'] if case in STORAGE_ATOMIC_CASES else case+'.comp')
            mode=None if stage is None else stage.get('mode')
            tail=(((['--expect-image-write-fault'] if args.image_accepted_matrix else
                     ['--expect-storage-fault','write' if mode=='accepted-write' else mode])
                   if mode not in (None,'healthy') else [])+
                  ['--physical-base',str(stage['base'])] if stage is not None else
                (['--capture-only'] if args.capture_only else ['--expect-image-source-fault'] if args.expect_image_source_fault else
                 ['--expect-image-permission-fault',args.expect_image_permission_fault] if args.expect_image_permission_fault else
                 ['--expect-image-reset',args.expect_image_reset] if args.expect_image_reset else [])+
                (['--physical-base',str(args.physical_base)] if args.physical_base is not None else []))
            run([binary,args.profile_wire.resolve(),session.resolve(),sources/source,case]+tail,
                'actual-compute-capture-'+case+('-phase-'+str(stage['index']) if stage is not None else '')
                if matrix or stage is not None else 'actual-compute-capture',env)
        print('Actual Mesa/Linux compute ' + ('CPU capture only' if args.capture_only else 'external-DUT protocol') + ' completed: ' + str(out))
        return
    run([binary, sources] + ([args.profile_wire.resolve(strict=True)] if sample_graphics else []), "actual-acceptance", env)
    if typed_images or image_atomics:
        print('Real Mesa typed image compiler acceptance PASS (CPU only): ' + str(out))
        return
    if shared_memory:
        # Active compiler-to-CU inputs only. The caller removes this private
        # build after the explicit RTL qualifier has consumed the words.
        names = ["shared-atomic-%d" % op for op in range(10)] + [
            "shared-atomic-i-%d" % op for op in (0, 1, 2, 3, 4, 9)]
        digest = hashlib.sha256()
        for name in names:
            digest.update((name + "\n").encode("ascii"))
            digest.update((sources / (name + ".native.words")).read_bytes())
        print("ACTUAL_MESA_SHARED_ATOMIC_INPUT_SHA256=" + digest.hexdigest())
        digest = hashlib.sha256()
        for name in [n.replace('shared-atomic-', 'shared-dynamic-') for n in names]:
            digest.update((name + "\n").encode("ascii"))
            digest.update((sources / (name + ".native.words")).read_bytes())
        print("ACTUAL_MESA_SHARED_DYNAMIC_INPUT_SHA256=" + digest.hexdigest())
    if graphics_uniforms:
        if sample_graphics:
            from test_gallium_sample_graphics_uniforms import validate_native_metadata
        else:
            from test_gallium_graphics_uniforms import validate_native_metadata
        validate_native_metadata(sources)
        from native_graphics_uniform_oracle import self_test
        self_test(out)
        if native_kernel:
            marker = "ACTUAL_SAMPLE_GRAPHICS_CPU_CAPTURE_PASS records=2 originalMesaABI1=true originalGUR=true completionBytes=16384 GPU=false hardwareKick=modeled" if sample_graphics else "ACTUAL_GRAPHICS_NATIVE_OWNER_RETIRED records=2 observed=true" if active_host else ("ACTUAL_GRAPHICS_NATIVE_HANDLER_PASS realMesa=true realIoctl=true preparedOwners=2 "
                      "sourceObserver=true sameOriginalGEM=true GPU=false hardwareKick=modeled")
            if (out / "actual-acceptance.log").read_text().splitlines().count(marker) != 1:
                raise RuntimeError("actual native handler did not complete both CPU qualification records")
            validate_native_metadata(sources, "native-next")
            from native_graphics_uniform_oracle import expected_color
            descriptions = [json.loads((sources / (prefix + ".source.json")).read_text())
                            for prefix in ("native", "native-next")]
            colors = [expected_color(record) for record in descriptions]
            if not all(all(color) for color in colors) or colors[0] == colors[1]:
                raise RuntimeError("independent original-source oracle must distinguish both nonzero colors")
            if descriptions[0]["color"]["physical_base"] == descriptions[1]["color"]["physical_base"]:
                raise RuntimeError("simultaneous owners must have distinct mutable frame allocations")
            if sample_graphics:
                from test_gallium_sample_graphics_uniforms import validate_source_plans
                validate_source_plans(sources)
    if artifacts:
        manifest = "format=1\n" + "".join(p.name + ".sha256=" + hashlib.sha256(p.read_bytes()).hexdigest() + "\n"
            for p in sorted(artifacts.iterdir()))
        (artifacts / "manifest.properties").write_text(manifest)
    sample_profile = {}
    if sample_graphics:
        from test_gallium_sample_graphics_uniforms import capture_profile
        sample_profile = capture_profile(args.profile_wire)
    (out / "result.json").write_text(json.dumps({"status": "PASS", "GPU_execution": bool(active_host),
        **sample_profile,
        **({"nativeJobVersion": 2, "nativeFrameVersion": 3, "nativeCompletionVersion": 2,
            "shaderABI": 1, "fullResourceQualification": False, "sampleBuiltinQualification": False,
            "hardwareKick": "modeled"} if sample_graphics else {}),
        "API_compute_enabled": False, "binary_sha256": hashlib.sha256(binary.read_bytes()).hexdigest(),
        "scope": ("actual linked Mesa ESSL/NIR/TGSI and callbacks/lib, production native ioctl/private owners, "
                  "actual complete-host active execution and independent original-source image/guard oracles; no clock or FPS qualification") if active_host else
                 ("actual linked Mesa ESSL/NIR/TGSI and callbacks/lib, production native ioctl/scheduler/private owner/MMU, "
                  "two original-GEM snapshots with independent source observer; modeled OS/fences/hardware kick, no GPU execution") if native_kernel else
                 "actual linked Mesa ESSL/NIR/TGSI, stage-tracker binding, original-GEM view planning and native-word CPU oracle; modeled OS/GEM, no production GNJ submit or GPU execution" if graphics_uniforms else
                 ("real Mesa GLSL/NIR/TGSI, callbacks/lib, extracted kernel resource ioctl/prepare/snapshot/scheduler; "
                  "independent CPU word/record oracle, modeled OS/GEM/VM/MMIO, no GPU or real page walk") if buffer_resources else
                 "real Mesa GLSL/NIR/TGSI + real callbacks/lib/kernel word validator; modeled kernel OS/GEM boundary"}, indent=2) + "\n")
    print(("Real GLSL graphics uniform frontend" if graphics_uniforms else "Real GLSL compute " + ("indirect submission" if indirect_compute else "shared publication" if shared_publication else "atomic counters" if atomic_counters else "image ordering" if image_ordering else "texture namespaces" if texture_namespaces else "storage atomics" if storage_atomics else "memory barriers" if memory_barriers else "shared memory" if shared_memory else "buffer resources" if buffer_resources else "control-flow" if control_flow else "uniforms")) + (" active owner execution acceptance PASS: " if active_host else " CPU acceptance PASS: ") + str(out))


if __name__ == "__main__":
    main()
