#!/usr/bin/env python3
"""CPU-only uniform-patch staging checks on a private pinned Mesa source subset."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess

from apply_mesa_gles_uniform_patch import (
    ST_NIR_OBJECT, ST_NIR_LINKED_POSTIMAGE, SEPARATE_OUTPUT_PATCH, SINGLE_FILE_PATCHES,
    RESET_NOTIFICATION_PATCH, ROBUST_MANAGER_POSTIMAGE, DRAW_DEBUG_PATCH, COMPUTE_DEBUG_POSTIMAGE,
    ROBUST_CONTEXT_PATCH, LEGACY_CONTEXT_PATCH, GLES_MANAGER_POSTIMAGE, LEGACY_ROBUST_POSTIMAGES,
    CONTEXT_SAMPLE_SHADING_PATCH, ES_SAMPLE_PATCH, ES_SAMPLE_POSTIMAGE, GLES_CONTEXT_POSTIMAGE, GLES_EXTENSIONS_POSTIMAGE,
    DEPTH_CUBE_PATCH, DEPTH_CUBE_POSTIMAGE, ES_TEXTURE_FORMATS_PATCH, ES_TEXTURE_FORMATS_POSTIMAGE,
    ES_VERTEX_FEEDBACK_PATCH, ES_VERTEX_FEEDBACK_POSTIMAGE,
    ES_GPU_SHADER5_PATCH, ES_GPU_SHADER5_POSTIMAGE, ES_CUBE_ARRAY_PATCH, ES_CUBE_ARRAY_POSTIMAGE,
    ES_GEOMETRY_SHADER_PATCH, ES_GEOMETRY_SHADER_POSTIMAGE, ES_TESSELLATION_SHADER_PATCH,
    ES_TESSELLATION_SHADER_POSTIMAGE, ES32_VERSION_GATES_PATCH, ES32_VERSION_GATES_POSTIMAGE, TESS_LIMITS_PATCH,
    OUTPUT_LINK_PATCH, STAGE_COMPONENTS_POSTIMAGE,
    ES_EXTENSION_GATES_PATCH, ES_UBO_ALIGNMENT_POSTIMAGE, ES_UBO_ALIGNMENT_PATCH,
    DEFAULT_ES32_POSTIMAGE, DEFAULT_ES32_PATCH, JOINT_TEXTURE_POSTIMAGE, JOINT_TEXTURE_PATCH, JOINT_CAPACITY_POSTIMAGE,
    JOINT_CAPACITY_PATCH, ES32_OUTPUT_POSTIMAGE,
    ES32_OUTPUT_PATCH, JOINT_STAGE_POSTIMAGE, JOINT_STAGE_PATCH, ES32_COMBINED_STORAGE_POSTIMAGE, ES32_COMBINED_STORAGE_PATCH,
    CSO_JOINT_STAGE_PATCH, CSO_CALLBACK_POSTIMAGE, ES32_IMAGE_SIZE_POSTIMAGE,
    ES32_IMAGE_SIZE_PATCH, ES32_STAGE_LIMITS_POSTIMAGE,
    ES32_STAGE_LIMITS_PATCH, ES32_DISCOVERY_POSTIMAGE, ES32_DISCOVERY_PATCH, TESS_LIMITS_POSTIMAGE,
    OCCLUSION_QUERY_PATCH, OCCLUSION_QUERY_POSTIMAGE,
    PUBLIC_BLOCKS_POSTIMAGE, PUBLIC_BLOCK_PATCH, SAMPLE_SHADING_PATCH, SAMPLE_SHADING_POSTIMAGE,
    LOST_OBJECT, LOST_POSTIMAGE, DIRECT_LOST_POSTIMAGE, GLTHREAD_RESET_PATCH,
    FRAMEBUFFER_PATCH, VERSION_VARYING_POSTIMAGE,
    VERSION_OBJECT, VERSION_POSTIMAGE, VERSION_UNIFORM_POSTIMAGE, VARYING_PATCH,
    OVERLAY_SOURCES, QUERY_OBJECT, QUERY_POSTIMAGE, SOURCES, STATE_TRACKER, TEXTURE_OBJECT, TEXTURE_POSTIMAGE,
    STAGE_LINK_OBJECT, STAGE_LINK_POSTIMAGE, CSO_OBJECT, CSO_POSTIMAGE, VERTEX_ARRAY_OBJECT, VERTEX_ARRAY_POSTIMAGE,
    CSO_GEOMETRY_POSTIMAGE, CSO_CALLBACK_PATCH, RESET_OBJECT, RESET_POSTIMAGE,
    NTT_OBJECT, NTT_POSTIMAGE, READPIX_OBJECT, READPIX_POSTIMAGE,
    DEBUG_OBJECT, DEBUG_POSTIMAGE, LABEL_OBJECT, LABEL_POSTIMAGE, STAGE_QUERY_OBJECT, STAGE_QUERY_POSTIMAGE,
)
from apply_mesa_uniform_index_patch import BEFORE, AFTER, SOURCE

ROOT = Path(__file__).resolve().parents[1]
BASE = "234055882d7a25f843369c1022a1f5ed149b90cd"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mesa", type=Path, required=True, help="read-only pinned Mesa Git source")
    parser.add_argument("--out", type=Path, required=True, help="new private output directory")
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    mesa = out / "mesa"
    paths = ["VERSION", str(SOURCE), "meson.build", "meson_options.txt", "src/gallium/meson.build",
             "src/mesa/main/extensions_table.h", "src/mapi/glapi/gen/ARB_sync.xml",
             "src/egl/drivers/dri2/egl_dri2.c", "src/gbm/backends/dri/gbm_dri.c",
             "src/gallium/auxiliary/target-helpers/drm_helper.h",
             "src/gallium/auxiliary/target-helpers/drm_helper_public.h",
             "src/gallium/auxiliary/pipe-loader/pipe_loader_drm.c",
             "src/gallium/targets/dri/target.c", "src/gallium/targets/dri/meson.build"]
    paths.extend(map(str, OVERLAY_SOURCES))
    for relative in paths:
        data = subprocess.check_output(["git", "show", BASE + ":" + relative], cwd=args.mesa)
        target = mesa / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
    source = mesa / SOURCE
    assert hashlib.sha256(source.read_bytes()).hexdigest() == BEFORE
    env = os.environ.copy()
    env["MESA"] = str(mesa)
    commands = []

    def run(argv, ok=True):
        commands.append(list(map(str, argv)))
        result = subprocess.run(argv, cwd=ROOT, env=env, capture_output=True, text=True)
        with (out / "test.log").open("a") as log:
            log.write(result.stdout + result.stderr)
        assert (result.returncode == 0) == ok, result.stderr

    stage = ["bash", str(ROOT / "scripts/stage_mesa_opengpu.sh")]
    check = ["python3", str(ROOT / "scripts/apply_mesa_uniform_index_patch.py"), "--mesa", str(mesa), "--check"]
    run(check, False)
    run(stage)
    # A dirty Mesa checkout can hide missing driver headers. Check the first
    # staging pass before any previous copy or extra include path can help.
    staged = mesa / "src/gallium/drivers/opengpu"
    local = re.compile(r'^\s*#\s*include\s*"((?:\.\./|opengpu|pipe_opengpu|gpu_)[^"]*)"', re.M)
    for unit in staged.glob("*.[ch]"):
        for header in local.findall(unit.read_text()):
            assert "/" not in header and (staged / header).is_file(), (unit.name, header)
    first = {str(p.relative_to(mesa)): hashlib.sha256(p.read_bytes()).hexdigest()
             for p in mesa.rglob("*") if p.is_file()}
    assert first[str(SOURCE)] == AFTER
    assert first[str(VERSION_OBJECT)] == VERSION_POSTIMAGE
    assert first[str(QUERY_OBJECT)] == QUERY_POSTIMAGE
    assert first[str(STAGE_QUERY_OBJECT)] == STAGE_QUERY_POSTIMAGE
    assert first[str(NTT_OBJECT)] == NTT_POSTIMAGE
    assert first[str(READPIX_OBJECT)] == READPIX_POSTIMAGE
    assert first[str(DEBUG_OBJECT)] == DEBUG_POSTIMAGE
    assert first[str(LABEL_OBJECT)] == LABEL_POSTIMAGE
    assert first[str(LOST_OBJECT)] == LOST_POSTIMAGE
    assert first[str(RESET_OBJECT)] == RESET_POSTIMAGE
    assert first[str(TEXTURE_OBJECT)] == TEXTURE_POSTIMAGE
    assert first[str(CSO_OBJECT)] == CSO_POSTIMAGE
    assert first[str(VERTEX_ARRAY_OBJECT)] == VERTEX_ARRAY_POSTIMAGE
    assert first[str(STAGE_LINK_OBJECT)] == STAGE_LINK_POSTIMAGE
    for name, (_, after) in SOURCES.items():
        assert first[str(STATE_TRACKER / name)] == after
    run(check)
    run(stage)
    assert first == {str(p.relative_to(mesa)): hashlib.sha256(p.read_bytes()).hexdigest()
                     for p in mesa.rglob("*") if p.is_file()}
    extensions = mesa / STATE_TRACKER / "st_extensions.c"
    context = mesa / STATE_TRACKER / "st_context.c"
    reverse = ["patch", "-p1", "--batch", "--fuzz=0", "--no-backup-if-mismatch", "--reverse",
               "--directory", str(mesa), "--input"]
    run([*reverse, str(GLTHREAD_RESET_PATCH)])
    assert hashlib.sha256((mesa / LOST_OBJECT).read_bytes()).hexdigest() == DIRECT_LOST_POSTIMAGE
    run(stage)
    assert hashlib.sha256((mesa / LOST_OBJECT).read_bytes()).hexdigest() == LOST_POSTIMAGE
    run([*reverse, str(FRAMEBUFFER_PATCH)])
    assert hashlib.sha256((mesa / VERSION_OBJECT).read_bytes()).hexdigest() == VERSION_VARYING_POSTIMAGE
    run(stage)
    assert hashlib.sha256((mesa / VERSION_OBJECT).read_bytes()).hexdigest() == VERSION_POSTIMAGE
    run([*reverse, str(FRAMEBUFFER_PATCH)])
    run([*reverse, str(VARYING_PATCH)])
    assert hashlib.sha256((mesa / VERSION_OBJECT).read_bytes()).hexdigest() == VERSION_UNIFORM_POSTIMAGE
    run(stage)
    assert hashlib.sha256((mesa / VERSION_OBJECT).read_bytes()).hexdigest() == VERSION_POSTIMAGE
    manager = mesa / STATE_TRACKER / "st_manager.c"
    run([*reverse, str(SEPARATE_OUTPUT_PATCH)])
    assert hashlib.sha256((mesa / ST_NIR_OBJECT).read_bytes()).hexdigest() == ST_NIR_LINKED_POSTIMAGE
    run([*reverse, str(DRAW_DEBUG_PATCH)])
    assert hashlib.sha256((mesa / DEBUG_OBJECT).read_bytes()).hexdigest() == COMPUTE_DEBUG_POSTIMAGE
    run([*reverse, str(RESET_NOTIFICATION_PATCH)])
    assert hashlib.sha256(manager.read_bytes()).hexdigest() == ROBUST_MANAGER_POSTIMAGE
    run(stage)
    assert hashlib.sha256((mesa / ST_NIR_OBJECT).read_bytes()).hexdigest() == SINGLE_FILE_PATCHES[ST_NIR_OBJECT][1]
    assert hashlib.sha256((mesa / DEBUG_OBJECT).read_bytes()).hexdigest() == DEBUG_POSTIMAGE
    assert hashlib.sha256(manager.read_bytes()).hexdigest() == SOURCES["st_manager.c"][1]
    run([*reverse, str(RESET_NOTIFICATION_PATCH)])
    run([*reverse, str(ROBUST_CONTEXT_PATCH)])
    assert hashlib.sha256(manager.read_bytes()).hexdigest() == GLES_MANAGER_POSTIMAGE
    run(["patch", "-p1", "--batch", "--fuzz=0", "--directory", str(mesa), "--input", str(LEGACY_CONTEXT_PATCH)])

    def restore_ubo_alignment():
        run([*reverse, str(ES_EXTENSION_GATES_PATCH)])
        assert hashlib.sha256(extensions.read_bytes()).hexdigest() == ES_UBO_ALIGNMENT_POSTIMAGE

    restore_ubo_alignment()
    run(stage)
    assert hashlib.sha256(extensions.read_bytes()).hexdigest() == SOURCES["st_extensions.c"][1]

    def restore_joint_stage():
        restore_ubo_alignment()
        run([*reverse, str(ES_UBO_ALIGNMENT_PATCH)])
        assert hashlib.sha256(extensions.read_bytes()).hexdigest() == DEFAULT_ES32_POSTIMAGE
        run([*reverse, str(DEFAULT_ES32_PATCH)])
        assert hashlib.sha256(extensions.read_bytes()).hexdigest() == JOINT_TEXTURE_POSTIMAGE
        run([*reverse, str(JOINT_TEXTURE_PATCH)])
        assert hashlib.sha256(extensions.read_bytes()).hexdigest() == JOINT_CAPACITY_POSTIMAGE
        run([*reverse, str(JOINT_CAPACITY_PATCH)])
        assert hashlib.sha256(extensions.read_bytes()).hexdigest() == ES32_OUTPUT_POSTIMAGE
        run([*reverse, str(ES32_OUTPUT_PATCH)])
        assert hashlib.sha256(extensions.read_bytes()).hexdigest() == JOINT_STAGE_POSTIMAGE

    restore_joint_stage()
    run([*reverse, str(OUTPUT_LINK_PATCH)])
    linked = mesa / STAGE_LINK_OBJECT
    assert hashlib.sha256(linked.read_bytes()).hexdigest() == STAGE_COMPONENTS_POSTIMAGE
    run(stage)
    assert hashlib.sha256(linked.read_bytes()).hexdigest() == STAGE_LINK_POSTIMAGE
    assert hashlib.sha256(extensions.read_bytes()).hexdigest() == SOURCES["st_extensions.c"][1]

    def restore_stage_limits():
        restore_joint_stage()
        run([*reverse, str(JOINT_STAGE_PATCH)])
        assert hashlib.sha256(extensions.read_bytes()).hexdigest() == ES32_COMBINED_STORAGE_POSTIMAGE
        run([*reverse, str(ES32_COMBINED_STORAGE_PATCH)])
        assert hashlib.sha256(extensions.read_bytes()).hexdigest() == ES32_IMAGE_SIZE_POSTIMAGE
        run([*reverse, str(ES32_IMAGE_SIZE_PATCH)])
        assert hashlib.sha256(extensions.read_bytes()).hexdigest() == ES32_STAGE_LIMITS_POSTIMAGE

    restore_stage_limits()
    run(stage)
    assert hashlib.sha256(extensions.read_bytes()).hexdigest() == SOURCES["st_extensions.c"][1]

    def restore_discovery():
        restore_stage_limits()
        run([*reverse, str(ES32_STAGE_LIMITS_PATCH)])
        assert hashlib.sha256(extensions.read_bytes()).hexdigest() == ES32_DISCOVERY_POSTIMAGE

    restore_discovery()
    run(stage)
    assert hashlib.sha256(extensions.read_bytes()).hexdigest() == SOURCES["st_extensions.c"][1]

    # Upgrade the two pinned revisions that overstated buffer robustness.
    def restore_old_gates():
        restore_discovery()
        run([*reverse, str(ES32_DISCOVERY_PATCH)])
        assert hashlib.sha256(extensions.read_bytes()).hexdigest() == TESS_LIMITS_POSTIMAGE

    restore_old_gates()
    run(stage)
    assert hashlib.sha256(extensions.read_bytes()).hexdigest() == SOURCES["st_extensions.c"][1]
    for index in (1, 0):
        restore_old_gates()
        if not index:
            run([*reverse, str(TESS_LIMITS_PATCH)])
        marker = b"      extensions->KHR_robustness = GL_TRUE;\n"
        old = b"      extensions->ARB_robust_buffer_access_behavior = GL_TRUE;\n" + marker
        extensions.write_bytes(extensions.read_bytes().replace(marker, old))
        assert hashlib.sha256(extensions.read_bytes()).hexdigest() == LEGACY_ROBUST_POSTIMAGES[index]
        run(stage)
        assert hashlib.sha256(manager.read_bytes()).hexdigest() == SOURCES["st_manager.c"][1]
        assert hashlib.sha256(extensions.read_bytes()).hexdigest() == SOURCES["st_extensions.c"][1]
    run([*reverse, str(CSO_JOINT_STAGE_PATCH)])
    assert hashlib.sha256((mesa / CSO_OBJECT).read_bytes()).hexdigest() == CSO_CALLBACK_POSTIMAGE
    run([*reverse, str(CSO_CALLBACK_PATCH)])
    assert hashlib.sha256((mesa / CSO_OBJECT).read_bytes()).hexdigest() == CSO_GEOMETRY_POSTIMAGE
    run(stage)
    assert hashlib.sha256((mesa / CSO_OBJECT).read_bytes()).hexdigest() == CSO_POSTIMAGE
    restore_old_gates()
    run([*reverse, str(TESS_LIMITS_PATCH)])
    assert hashlib.sha256(extensions.read_bytes()).hexdigest() == ES32_VERSION_GATES_POSTIMAGE
    run(stage)
    assert hashlib.sha256(extensions.read_bytes()).hexdigest() == SOURCES["st_extensions.c"][1]
    restore_old_gates()
    run([*reverse, str(TESS_LIMITS_PATCH)])
    run([*reverse, str(ES32_VERSION_GATES_PATCH)])
    run([*reverse, str(ES_TESSELLATION_SHADER_PATCH)])
    run([*reverse, str(ES_GEOMETRY_SHADER_PATCH)])
    run([*reverse, str(ES_CUBE_ARRAY_PATCH)])
    run([*reverse, str(ES_GPU_SHADER5_PATCH)])
    assert hashlib.sha256(extensions.read_bytes()).hexdigest() == ES_VERTEX_FEEDBACK_POSTIMAGE
    run([*reverse, str(ES_VERTEX_FEEDBACK_PATCH)])
    assert hashlib.sha256(extensions.read_bytes()).hexdigest() == DEPTH_CUBE_POSTIMAGE
    run(stage)
    assert hashlib.sha256(extensions.read_bytes()).hexdigest() == SOURCES["st_extensions.c"][1]
    restore_old_gates()
    run([*reverse, str(TESS_LIMITS_PATCH)])
    run([*reverse, str(ES32_VERSION_GATES_PATCH)])
    run([*reverse, str(ES_TESSELLATION_SHADER_PATCH)])
    run([*reverse, str(ES_GEOMETRY_SHADER_PATCH)])
    run([*reverse, str(ES_CUBE_ARRAY_PATCH)])
    run([*reverse, str(ES_GPU_SHADER5_PATCH)])
    run([*reverse, str(ES_VERTEX_FEEDBACK_PATCH)])
    run([*reverse, str(DEPTH_CUBE_PATCH)])
    assert hashlib.sha256(extensions.read_bytes()).hexdigest() == ES_TEXTURE_FORMATS_POSTIMAGE
    run([*reverse, str(ES_TEXTURE_FORMATS_PATCH)])
    assert hashlib.sha256(extensions.read_bytes()).hexdigest() == OCCLUSION_QUERY_POSTIMAGE
    run([*reverse, str(OCCLUSION_QUERY_PATCH)])
    assert hashlib.sha256(extensions.read_bytes()).hexdigest() == ES_SAMPLE_POSTIMAGE
    run(stage)
    assert hashlib.sha256(extensions.read_bytes()).hexdigest() == SOURCES["st_extensions.c"][1]
    run([*reverse, str(CONTEXT_SAMPLE_SHADING_PATCH)])
    assert hashlib.sha256(context.read_bytes()).hexdigest() == GLES_CONTEXT_POSTIMAGE
    restore_old_gates()
    run([*reverse, str(TESS_LIMITS_PATCH)])
    run([*reverse, str(ES32_VERSION_GATES_PATCH)])
    run([*reverse, str(ES_TESSELLATION_SHADER_PATCH)])
    run([*reverse, str(ES_GEOMETRY_SHADER_PATCH)])
    run([*reverse, str(ES_CUBE_ARRAY_PATCH)])
    run([*reverse, str(ES_GPU_SHADER5_PATCH)])
    run([*reverse, str(ES_VERTEX_FEEDBACK_PATCH)])
    run([*reverse, str(DEPTH_CUBE_PATCH)])
    run([*reverse, str(ES_TEXTURE_FORMATS_PATCH)])
    run([*reverse, str(OCCLUSION_QUERY_PATCH)])
    run([*reverse, str(ES_SAMPLE_PATCH)])
    assert hashlib.sha256(extensions.read_bytes()).hexdigest() == SAMPLE_SHADING_POSTIMAGE
    run([*reverse, str(SAMPLE_SHADING_PATCH)])
    assert hashlib.sha256(extensions.read_bytes()).hexdigest() == PUBLIC_BLOCKS_POSTIMAGE
    run(stage)
    assert hashlib.sha256(context.read_bytes()).hexdigest() == SOURCES["st_context.c"][1]
    assert hashlib.sha256(extensions.read_bytes()).hexdigest() == SOURCES["st_extensions.c"][1]
    restore_old_gates()
    run([*reverse, str(TESS_LIMITS_PATCH)])
    run([*reverse, str(ES32_VERSION_GATES_PATCH)])
    run([*reverse, str(ES_TESSELLATION_SHADER_PATCH)])
    run([*reverse, str(ES_GEOMETRY_SHADER_PATCH)])
    run([*reverse, str(ES_CUBE_ARRAY_PATCH)])
    run([*reverse, str(ES_GPU_SHADER5_PATCH)])
    run([*reverse, str(ES_VERTEX_FEEDBACK_PATCH)])
    run([*reverse, str(DEPTH_CUBE_PATCH)])
    run([*reverse, str(ES_TEXTURE_FORMATS_PATCH)])
    run([*reverse, str(OCCLUSION_QUERY_PATCH)])
    run([*reverse, str(ES_SAMPLE_PATCH)])
    run([*reverse, str(SAMPLE_SHADING_PATCH)])
    run([*reverse, str(PUBLIC_BLOCK_PATCH)])
    assert hashlib.sha256(extensions.read_bytes()).hexdigest() == GLES_EXTENSIONS_POSTIMAGE
    run(stage)
    assert first == {str(p.relative_to(mesa)): hashlib.sha256(p.read_bytes()).hexdigest()
                     for p in mesa.rglob("*") if p.is_file()}
    for path in (source, context, manager, extensions, mesa / QUERY_OBJECT, mesa / TEXTURE_OBJECT, mesa / CSO_OBJECT,
                 mesa / VERSION_OBJECT, mesa / VERTEX_ARRAY_OBJECT, mesa / STAGE_LINK_OBJECT, mesa / RESET_OBJECT, mesa / LABEL_OBJECT,
                 mesa / NTT_OBJECT, mesa / READPIX_OBJECT, mesa / DEBUG_OBJECT, mesa / STAGE_QUERY_OBJECT):
        patched = path.read_bytes()
        edited = patched + b"\n/* local unknown change */\n"
        path.write_bytes(edited)
        run(stage, False)
        assert path.read_bytes() == edited
        path.write_bytes(patched)
    (mesa / "VERSION").write_text("22.3.7\n")
    run(check, False)
    (out / "commands.json").write_text(json.dumps(commands, indent=2) + "\n")
    (out / "result.json").write_text(json.dumps({"status": "PASS", "Mesa_base": BASE,
        "before": BEFORE, "after": AFTER, "cases": ["unstaged rejected", "production stage",
        "exact postimages", "idempotent full stage", "upgrade earlier context and extension patches",
        "unknown source rejected unchanged", "wrong version rejected"]}, indent=2) + "\n")
    print("Mesa production uniform staging checks PASS")


if __name__ == "__main__":
    main()
