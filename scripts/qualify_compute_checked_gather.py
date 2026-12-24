#!/usr/bin/env python3
"""Replay Mesa compute and graphics on a qualified shared sample and geometry DUT."""
import argparse
import fcntl
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
from functools import partial
from concurrent.futures import ThreadPoolExecutor

from compute_checked_gather_source import public_image_fault_plan, public_gles31_ready, ready, verify, verify_public_gles31
from compute_indirect_draw import run_indirect_draw
from compute_indirect_oracle import Originals
from compute_rendered_attachment import run_attachment
from compute_owner_cases import (GRAPHICS_ARITHMETIC_CASES, BITFIELD_CASES, BITFIELD_SCHEMA, CARRY_BORROW_CASE, CARRY_BORROW_SCHEMA,
                                 CHECKED_GATHER_CASE, CHECKED_GATHER_CASES,
                                 CHECKED_GATHER_ATTACHMENT_CASES,
                                 FP32_CASE, FP32_SCHEMA, FP32_EDGES_CASE, FP32_EDGES_SCHEMA,
                                 HALF_PACKING_CASE, HALF_PACKING_SCHEMA,
                                 INTEGER_ABS_SIGN_CASE, INTEGER_ABS_SIGN_SCHEMA, INTEGER_MINMAX_CASE, INTEGER_MINMAX_SCHEMA,
                                 NORMALIZED_PACKING_FORMATS, NORMALIZED_PACKING_SCHEMA, checked_gather_shader)
from compute_owner_controller import atomic, finish_compute_session, finish_owner_cleanup, input_digest, wait_file
from compute_owner_oracle import SparseMemory, verify as verify_compute
from compute_owner_protocol import profile_bytes, strict_json
from native_sample_owner_protocol import bridge_profile_bytes, profile_bytes as sample_profile_bytes
from native_vertex_fetch_oracle import INDEX_WIDTHS
from owner_process_lifetime import CleanupIncomplete, remove_container, stop_group
from owner_resource_contract import SAMPLE_JOINT_BUFFER_PROFILE, SAMPLE_JOINT_GEOMETRY_PROFILE, SAMPLE_JOINT_RESOURCE_PROFILE
from qualify_native_joint_geometry_live import (VERILATOR_LOCK, check_inputs, digest, link_verilator_program,
    observe_es32_capabilities, observe_graphics_capabilities, regular, require, verilator_qualification)

ROOT = Path(__file__).resolve().parents[1]
INDIRECT_RECOVERY = '-bounded-indirect-recovery'
INDIRECT_FAULT = '-bounded-indirect-fault'
INDIRECT_COMPUTE_SUFFIXES = (INDIRECT_RECOVERY, INDIRECT_FAULT, '-bounded-indirect', '-bounded-counter')
WALK_RECOVERY = {'-image-root-recovery': 'root', '-image-leaf-recovery': 'leaf'}
GDF_RECOVERY_MODES = ('-image-gdf-recovery', '-image-gdf-log-recovery')
IMAGE_RECOVERY_MODES = (*WALK_RECOVERY, *GDF_RECOVERY_MODES, '-image-log-recovery', '-image-recovery', '-image-fetch-recovery')
IMAGE_GROUPS = {'-image-group-shared': (128, 1, 1), '-image-group-shared-xyz': (4, 4, 8),
                '-image-group-shared-mixed': (4, 3, 8),
                '-image-group-x': (128, 1, 1), '-image-group-y': (1, 128, 1),
                '-image-group-z': (1, 1, 128), '-image-group-xyz': (4, 4, 8)}
ENTRY_WATCHDOGS = {f'-image-{target}-watchdog': target for target in ('root', 'leaf', 'fetch')}
PUBLIC_IMAGE_MODES = (*IMAGE_GROUPS, *IMAGE_RECOVERY_MODES, '-image-watchdog', *ENTRY_WATCHDOGS, '-image-write-watchdog', '-image-read-fault', '-image-debug', '-image-atomics', '-image-contention', '-image-bounds', '-image-bounds-y', '-image-bounds-y-mip2',
                      '-image-bounds-array', '-image-bounds-cube', '-image-bounds-3d',
                      '-image-bounds-cube-mip', '-image-bounds-cube-mip-plane',
                      '-image-bounds-array-mip', '-image-bounds-3d-mip',
                      '-image-bounds-array-mip-plane', '-image-bounds-3d-mip-plane')
PUBLIC_COMPUTE_MODES = {
    **{suffix: f'full {shape} workgroup with image atomics and SSBO readback'
       for suffix, shape in IMAGE_GROUPS.items()},
    '-image-bounds-array-mip-plane': 'robust 2D atomics on layer 1 of array mip 1',
    '-image-bounds-3d-mip-plane': 'robust 2D atomics on slice 1 of volume mip 1',
    '-image-bounds-array-mip': 'robust array layer atomics at mip 1 between guarded levels',
    '-image-bounds-3d-mip': 'robust volume depth atomics at mip 1 between guarded levels',
    '-image-bounds-cube-mip': 'robust six-face cube atomics at mip 1',
    '-image-bounds-cube-mip-plane': 'robust 2D atomics on the last cube face at mip 1',
    '-image-bounds-cube': 'robust image atomics on all six cube faces and invalid faces',
    '-image-bounds-array': 'robust image atomics across both array layer boundaries',
    '-image-bounds-3d': 'robust image atomics across both volume depth boundaries',
    '-image-bounds-y-mip2': 'robust 2D image atomics across both Y boundaries at mip 2',
    '-image-bounds-y': 'robust R32UI and R32F atomics across both Y boundaries',
    '-image-bounds': 'robust R32UI and R32F atomics at and outside both row edges',
    '-image-contention': 'two workgroups contending on R32UI add and R32F exchange',
    **{suffix: f'Sv32 {level} read failure, live Linux IRQ and same-context retry'
       for suffix, level in WALK_RECOVERY.items()},
    '-image-fetch-recovery': 'compute instruction fetch fault and same-context retry on retained GEMs',
    '-image-gdf-log-recovery': 'queued GDF1 compute error preserved across overflow, short read and retry',
    '-image-gdf-recovery': 'Linux GDF1 reads and POP on live AXI during a failed image dispatch and retry',
    '-image-log-recovery': 'queued device error across log overflow and same-context retry',
    '-image-recovery': 'physical image fault and same-context retry on retained GEMs',
    '-image-root-watchdog': 'Linux watchdog during a held Sv32 root table read',
    '-image-leaf-watchdog': 'Linux watchdog during a held Sv32 leaf table read',
    '-image-fetch-watchdog': 'Linux watchdog during the first compute instruction read',
    '-image-write-watchdog': 'Linux watchdog during a held image write response and public reset attribution',
    '-image-watchdog': 'Linux watchdog during a held image read and public reset attribution',
    '-image-read-fault': 'physical image read failure, failed fence and GLES debug callback',
    '-image-debug': 'rejected compute submissions, scoped driver diagnostics and successful retry',
    '-image-atomics': 'R32UI image add feeding R32F exchange with SSBO readback',
    '-bounded-storage': 'SSBO reads, writes and atomic adds across a partial last vector',
    '-bounded-counter': 'indirect dispatch with a one-word atomic counter binding',
    '': 'buffer lookup and gather',
    INDIRECT_RECOVERY: 'indirect count failure and same-context retry on retained allocations',
    INDIRECT_FAULT: 'indirect count read failure with live Linux GDF1 and labelled callback',
    '-bounded-indirect': 'robust short uniform and cross-page indirect dispatch counts',
    '-bounded': 'robust context RGB32UI fetch with two out-of-view lanes',
    '-i': 'signed RGB32I buffer lookup',
    '-f': 'floating-point RGB32F buffer lookup',
    '-border': 'integer border-color gather',
    '-msaa': 'multisample array lookup',
    '-flow': 'divergent loop, conditional SSBO stores and buffer fence',
    '-offset': 'two signed textureLodOffset reads with repeated coordinates',
}
GLES_BLEND_DRAWS = {
    '--gles31-dual-stage-msaa-draw': '32 textures and 24 full blocks with 4x masked indexed blending and resolve',
    '--gles31-dual-stage-indexed-draw': 'both stages with indexed blending, depth, stencil and scissor',
    '--gles31-shared-edge-clip-draw': 'two clipped triangles sharing an edge at large W',
    '--gles31-shared-edge-clip-cw-draw': 'clockwise clipped triangles sharing an edge at small W',
}
GLES32_UNIFORM_DRAWS = {
    '--gles32-joint-capacity-draw': 'draw with 60 full blocks and 80 textures across five public graphics stages',
    '--gles32-joint-shared-draw': 'share a full block across five public stages with 80 textures',
    '--gles32-bounding-box-draw': 'compare identical five-stage draws before and after shrinking the primitive bounding box',
    '--gles32-joint-uniforms': 'change a runtime uniform index across two public TCS, TES and GS draws',
    '--gles32-joint-uniform-range': 'expand one short UBO across public TCS, TES and GS without changing the index',
}
GLES32_SELECTOR_FAULTS = {
    f'--gles32-{stage}-selector-fault-draw': f'fault the {stage.upper()} selector and retry without reset'
    for stage in ('tcs', 'tes', 'gs')
}
GLES32_PATCH_FETCHES = {
    f'--gles32-{stage}-fetch-fault-draw': f'fault the {stage.upper()} entry instruction and retry without reset'
    for stage in ('vs', 'tcs', 'tes', 'gs')
}
GLES32_JOINT_DRAWS = {
    **GLES32_PATCH_FETCHES,
    **GLES32_SELECTOR_FAULTS,
    **GLES32_UNIFORM_DRAWS,
    '--gles32-reset-draw': 'cancel a live GLES 3.2 patch and check reset delivery on both submitting and idle contexts',
    '--gles32-timeout-draw': 'expire the command watchdog during a held GLES 3.2 patch and check both contexts',
    '--gles32-ubo-fault-draw': 'fault an in-range joint uniform read and retry without reset',
    '--gles32-fragment-ubo-fault-draw': 'fault a short fragment block and retry without reset',
    '--gles32-fragment-fetch-fault-draw': 'inject a physical fragment instruction read error and retry the patch',
    '--gles32-vertex-fault-draw': 'inject a physical vertex read error and retry the robust patch without reset',
    '--gles32-scheduler-timeout-draw': 'expire the scheduler job during a robust GLES 3.2 patch and poll the idle context first',
}
GLES32_FRAGMENT_DRAWS = {
    '--gles32-typed-blit-draw': 'three scissored linear RGBA16F to RGBA8 mip blits followed by projected lookups',
    '--gles32-region-copy-draw': 'a layered image copy, three destination mips and projected lookups',
    '--gles32-multisample-copy-draw': 'a cropped image copy followed by four multisample texture fetches',
    '--gles32-helper-derivatives-draw': 'quad derivatives at a primitive edge and conditional discard',
    '--gles32-fused-rounding-draw': 'fused and separate precise arithmetic on interpolated inputs',
    '--gles32-stage-precision-draw': 'vertex and fragment fused arithmetic with precise consumers',
}
UPLOAD_GROUPS = ('normalized', 'float', 'signed', 'unsigned', 'depth')
GLES_RENDERED_DEPTH = {
    f'--gles31-rendered-d{bits}-{comparison}': (bits, comparison)
    for bits in (16, 24) for comparison in ('lequal', 'gequal')
}
GLES32_EXTENSION_DRAWS = {
    '--gles32-srgb-decode-draw': 'two sampler objects decoding and skipping sRGB on the same texture',
    '--gles32-cube-array-draw': 'ESSL 3.10 sampling four cube layers with the OES geometry dependency',
    '--gles32-indexed-blend-draw': 'mixed EXT, OES and core indexed blend commands on four targets',
    '--gles32-android-gather-draw': 'ESSL 3.10 gather offsets enabled by the Android extension pack',
}
GLES_RESOURCE_DRAWS = {
    '--gles31-bounded-textures': 'bounded RGB32F vertex and fragment buffer fetches',
    '--gles32-robust-fragment-buffers': 'a robust fragment store at the end of a short SSBO view',
    '--gles32-robust-image-float-exchange': 'R32F exchanges at valid, missed and contended coordinates',
    '--gles32-robust-image-signed-atomics': 'R32I fragment atomic old values and bounds',
    '--gles32-robust-image-atomics': 'R32UI fragment atomic old values and bounds',
    '--gles32-robust-image-cube': 'robust cube image face bounds and dimensions',
    '--gles32-robust-image-depth': 'robust 3D image operations at both depth limits of a reduced mip',
    '--gles32-robust-image-layers': 'robust fragment array image loads, stores and dimensions across layer boundaries',
    '--gles32-robust-combined-stores': 'contended atomics with four short SSBOs alongside images and MRT',
    '--gles32-robust-fragment-images': 'robust fragment image accesses at both X and Y boundaries between mips',
    '--gles31-fragment-buffers': 'fragment SSBO load, atomic add, indexed store and a hardware atomic counter',
    '--gles31-combined-stores': 'four contended SSBO atomics and indexed stores with four images and four colors',
    '--gles31-combined-outputs': 'four fragment images, four SSBOs and four integer colors in one draw',
    '--gles31-fragment-images': 'four fragment image units with level-one loads and stores',
    **GLES_BLEND_DRAWS,
    **GLES32_EXTENSION_DRAWS,
    **GLES32_FRAGMENT_DRAWS,
    **{mode: f'D{bits} mip rendering followed by a linear {comparison.upper()} comparison'
       for mode, (bits, comparison) in GLES_RENDERED_DEPTH.items()},
    '--gles31-projective-draw': 'projected coordinates, implicit and explicit LOD and gradients on three mips',
    '--gles31-projective-offset-draw': 'signed projected offsets and a mip-size-dependent integer fetch',
    '--gles31-mip-sampler-draw': 'a bound sampler object, trilinear LOD clamps, subimage updates and swizzle',
    '--gles31-generated-mips-draw': 'regenerate immutable RGBA8 mips after a partial update and sample both LOD boundaries',
    **{f'--gles31-uploads-{group}': f'{group} uncompressed texture uploads and sampling'
       for group in UPLOAD_GROUPS},
    '--gles31-point-guard-band-draw': 'point footprints at extreme and partly visible coordinates',
    '--gles31-line-guard-band-draw': 'long lines across the raster guard band',
    '--gles31-d24-translated-planes-draw': 'two translated D24 planes near a half-depth tie',
    '--gles31-dual-stage-split-draw': '32 distinct textures across both stages',
    '--gles31-dual-stage-resources-draw': 'both stages at their resource limits',
    **{f'--gles31-full-input-{name}-draw': f'16 attributes, {8 * width}-bit restart indices and four instances'
       for name, width in INDEX_WIDTHS.items()},
}
PLAIN_COMPUTE_SCHEMAS = {
    'indirect-draw-args': 'opengpu-compute-indirect-draw-args-oracle-v1',
    FP32_CASE: FP32_SCHEMA,
    FP32_EDGES_CASE: FP32_EDGES_SCHEMA,
    HALF_PACKING_CASE: HALF_PACKING_SCHEMA,
    **dict.fromkeys(NORMALIZED_PACKING_FORMATS, NORMALIZED_PACKING_SCHEMA),
    **dict.fromkeys(BITFIELD_CASES, BITFIELD_SCHEMA),
    CARRY_BORROW_CASE: CARRY_BORROW_SCHEMA,
    INTEGER_MINMAX_CASE: INTEGER_MINMAX_SCHEMA,
    INTEGER_ABS_SIGN_CASE: INTEGER_ABS_SIGN_SCHEMA,
}


def producer_container(gpu, source, directory, image, name, timeout, *, public_gl=False):
    deps = gpu / 'depends'
    libraries = deps / 'aarch64-root/lib'
    runtime_libraries = []
    if public_gl:
        runtime_libraries.extend((deps / 'mesa-build/src/mapi/shared-glapi', deps / 'mesa-build/src/mapi/es2api'))
    runtime_libraries.append(libraries)
    env = dict(OPENGPU_MESA_DIR=deps / 'mesa', OPENGPU_MESA_BUILD=deps / 'mesa-build',
               OPENGPU_DRM_INCLUDE=deps / 'aarch64-root/include', LD_LIBRARY_PATH=':'.join(map(str, runtime_libraries)),
               OPENGPU_MESA_LINK_LIBS=f'-l:libz.so.1 {libraries}/libexpat.so.1.6.7',
               OPENGPU_COMPUTE_HOST_TIMEOUT=timeout, OPENGPU_NATIVE_HOST_TIMEOUT=timeout, PYTHONDONTWRITEBYTECODE=1,
               ASAN_OPTIONS='detect_leaks=0:abort_on_error=1', UBSAN_OPTIONS='halt_on_error=1:print_stacktrace=1')
    command = ['docker', 'run', '--rm', '--init', '--pull=never', '--network', 'none', '--read-only',
               '--tmpfs', '/tmp:rw,exec', '--name', name, '--cpus', '2', '--memory', '6144m',
               '-v', f'{source}:/source:ro', '-v', f'{deps}:{deps}:ro', '-v', f'{directory}:/replay:rw']
    for key, value in env.items():
        command.extend(('-e', f'{key}={value}'))
    return command + [image]


def producer(gpu, source, directory, image, name, timeout, case, profile_wire, prepare):
    command = producer_container(gpu, source, directory, image, name, timeout)
    profile = f'/replay/{profile_wire}'
    session = f'/replay/{case}'
    if prepare:
        return command + ['python3', '-B', '/source/scripts/test_gallium_compute_host.py', '--sanitize',
                          '--profile-wire', profile, '--build', '/replay/build', '--session', session, '--case', case]
    return command + ['/replay/build/compute_host_frontend', profile, session,
                      '/replay/build/glsl/' + checked_gather_shader(case), case]


def replay(gpu, source, directory, dut, image, timeout, cases, rendered_samples=(), indirect_layouts=(),
           public_gl_indirect=False, *, resource_bounds=False, reset_peer=None, hold_patch_fetch=None, gles_preflight=None, gles_resource_draw=None, gles_live=False, gles_compute=None,
           gles_sampler_array=False, gles_runtime_gather=False, gles_multisample_texture=False,
           gles_cube_texture=False, gles_cube_array_texture=False, gles_scissor_draw=False, gles_scissor_clamp_draw=False, gles_scissor_empty_draw=False, gles_scissor_outside_draw=False, gles_scissor_negative_origin_draw=False,
           gles_geometry_draw=False, gles_es32_geometry_draw=False, gles_viewport_draw=False, gles_viewport_negative_draw=False, gles_viewport_boundary_draw=False, gles_viewport_min_origin_draw=False, gles_viewport_clamp_draw=False,
           gles_line_draw=False, gles_line_endpoint_precision_draw=False, gles_point_draw=False, gles_point_subpixel_boundary_draw=False, gles_point_size_clamp_draw=False, gles_nan_point_size_draw=False, gles_zero_point_size_draw=False, gles_point_max_draw=False, gles_point_sizes_draw=False, gles_wide_line_draw=False, gles_invalid_line_width_draw=False, gles_wide_line_max_draw=False,
           gles_polygon_offset_draw=False, gles_polygon_offset_equal_draw=False, gles_polygon_offset_subunit_draw=False, gles_polygon_offset_factor_draw=False, gles_polygon_offset_units_draw=False, gles_polygon_offset_stencil_only_bypass_draw=False, gles_d32f_polygon_offset_draw=False, gles_polygon_offset_point_bypass_draw=False, gles_polygon_offset_line_bypass_draw=False, gles_polygon_offset_no_depth_bypass_draw=False, gles_polygon_offset_frag_depth_bypass_draw=False, gles_polygon_offset_positive_draw=False, gles_polygon_offset_slope_draw=False, gles_facing_cull_draw=False,
           gles_base_vertex_draw=False, gles_restart_draw=False, gles_ubyte_restart_draw=False, gles_ubyte_restart_offset_draw=False, gles_instanced_restart_draw=False, gles_uint_restart_draw=False, gles_uint_restart_offset_draw=False,
           gles_instanced_draw=False, gles_first_vertex_instanced_draw=False, gles_indexed_instanced_draw=False, gles_combined_input_draw=False, gles_divisor_draw=False, gles_depth_range_draw=False, gles_depth_range_reversed_draw=False, gles_depth_range_clamp_draw=False, gles_vec3_attribute_draw=False, gles_vec2_attribute_draw=False, gles_uint_index_draw=False, gles_ubyte_index_draw=False, gles_invalid_index_draw=False, gles_invalid_instanced_draw=False, gles_normalized_attribute_draw=False, gles_offset_normalized_draw=False, gles_normalized_divisor_draw=False, gles_mixed_attributes_divisor_draw=False, gles_offset_normalized_divisor_draw=False, gles_divisor2_draw=False, gles_s8_normalized_draw=False, gles_f16_draw=False, gles_s8_raw_draw=False, gles_u8_raw_draw=False, gles_unorm16_draw=False, gles_snorm16_draw=False, gles_s16_raw_draw=False, gles_u16_raw_draw=False, gles_u32_raw_draw=False, gles_s32_raw_draw=False, gles_unorm32_draw=False, gles_snorm32_draw=False, gles_unorm2101010_draw=False, gles_uint2101010_draw=False, gles_fixed16_draw=False, gles_mediump_draw=False, gles_uniform_block_draw=False, gles_vertex_uniform_block_draw=False, gles_full_resource_combo_draw=False, gles_ubo_alias_limit_draw=False, gles_edge_tie_draw=False, gles_fragcoord_draw=False, gles_discard_draw=False, gles_pointcoord_draw=False, gles_index_offset_draw=False, gles_uint_index_offset_draw=False, gles_indexed_strip_offset_draw=False, gles_lowp_draw=False, gles_depth_greater_draw=False, gles_invalid_depth_state_draw=False, gles_depth_always_draw=False, gles_depth_never_draw=False, gles_depth_notequal_draw=False, gles_depth_gequal_draw=False, gles_depth_lequal_draw=False, gles_depth_equal_draw=False, gles_depth_write_mask_draw=False, gles_d24_depth_quantization_draw=False, gles_color_mask_draw=False, gles_color_mask_zero_draw=False, gles_blend_minmax_draw=False, gles_blend_dst_color_draw=False, gles_blend_src_color_draw=False, gles_blend_inv_src_color_draw=False, gles_blend_dst_alpha_draw=False, gles_blend_inv_dst_alpha_draw=False, gles_blend_src_alpha_fract_draw=False, gles_blend_alpha_subtract_draw=False, gles_blend_reverse_subtract_draw=False, gles_blend_reverse_alpha_draw=False, gles_blend_inv_dst_color_draw=False, gles_blend_src_alpha_saturate_draw=False, gles_blend_cull_draw=False, gles_blend_depth_stencil_draw=False, gles_blend_alpha_draw=False, gles_invalid_vertex_binding_draw=False, gles_invalid_attribute_binding_draw=False, gles_invalid_attribute_state_draw=False, gles_additive_blend_draw=False, gles_blend_separate_draw=False, gles_blend_constant_draw=False, gles_blend_color_clamp_draw=False, gles_blend_constant_alpha_draw=False, gles_blend_inv_constant_color_draw=False, gles_blend_inv_constant_alpha_draw=False, gles_blend_mask_draw=False, gles_blend_subtract_draw=False, gles_blend_depth_draw=False, gles_blend_depth_scissor_draw=False, gles_stencil_test_draw=False, gles_stencil_always_draw=False, gles_stencil_scissor_draw=False, gles_stencil_lequal_draw=False, gles_stencil_gequal_draw=False, gles_stencil_greater_draw=False, gles_stencil_less_draw=False, gles_stencil_notequal_draw=False, gles_invalid_stencil_state_draw=False, gles_stencil_two_sided_draw=False, gles_stencil_ops_wrap_draw=False, gles_blend_stencil_draw=False, gles_depth_stencil_combo_draw=False, gles_depth_stencil_scissor_draw=False, gles_invalid_blend_state_draw=False, gles_four_attachments_draw=False, gles_four_attachments_scissor_draw=False, gles_four_attachments_blend_depth_draw=False, gles_four_attachments_blend_depth_stencil_draw=False, gles_four_attachments_blend_depth_scissor_draw=False, gles_four_attachments_independent_blend_draw=False, gles_four_attachments_independent_blend_depth_stencil_draw=False, gles_clip_draw=False, gles_viewport_scissor_clip_draw=False, gles_invalid_viewport_scissor_draw=False, gles_clip_state_combo_draw=False, gles_line_clip_draw=False, gles_clip_boundary_draw=False, gles_line_clip_varying_draw=False, gles_invalid_clip_state_draw=False, gles_side_clip_draw=False, gles_point_clip_draw=False, gles_perspective_clip_draw=False, gles_perspective_extreme_varying_draw=False, gles_perspective_extreme_clip_draw=False, gles_clip_varying_draw=False, gles_scissor_clear_draw=False, gles_scissor_clear_empty_draw=False, gles_scissor_outside_clear_draw=False, gles_cull_front_draw=False, gles_cull_front_cw_draw=False, gles_invalid_cull_state_draw=False, gles_flat_varying_draw=False, gles_flat_multi_draw=False, gles_flat_clip_draw=False, gles_cull_back_draw=False, gles_cull_front_back_draw=False, gles_frontfacing_draw=False, gles_s32_pure_draw=False, gles_u32_pure_draw=False, gles_u16_pure_draw=False, gles_s16_pure_draw=False, gles_u8_pure_draw=False, gles_s8_pure_draw=False,
           gles_triangle_fan_draw=False, gles_offset_attribute_draw=False,
           gles_triangle_strip_draw=False, gles_line_loop_draw=False,
           gles_line_strip_draw=False, gles_first_vertex_draw=False):
    build = dut / 'verilator'
    fragment_buffers = resource_bounds or (gles_preflight or gles_resource_draw) in ('--gles31-fragment-buffers', '--gles31-fragment-images')
    owner_profile = (SAMPLE_JOINT_RESOURCE_PROFILE if resource_bounds else
                     SAMPLE_JOINT_BUFFER_PROFILE if fragment_buffers else SAMPLE_JOINT_GEOMETRY_PROFILE)
    sample_executor, identities, _, sample = verilator_qualification(
        build, dut / 'rtl', ordered_dither=fragment_buffers, fragment_buffers=fragment_buffers,
        resource_bounds=resource_bounds)
    generation = strict_json(regular(build / 'generation.json'))
    require(sample and generation.get('joint_sample_inputs') is True, 'compute gather requires shared GJP6')
    flags = ['-include', str(source / 'scripts/native_verilator_initial_time.hpp')]
    publication = gles_compute == '--gles31-compute-textures-flow'
    short_indirect = (gles_compute or gles_preflight or '').endswith(INDIRECT_COMPUTE_SUFFIXES)
    phase_driver = short_indirect or (gles_compute or '').endswith(IMAGE_RECOVERY_MODES)
    if phase_driver:
        for dependency in ('compute_owner_driver.cpp', 'compute_owner_phase.hpp', 'compute_indirect_capture.hpp'):
            path = regular(source / 'scripts' / dependency)
            identities[path] = digest(path)
    driver = ('compute_indirect_owner_driver' if phase_driver else
              'compute_indirect_draw_driver' if indirect_layouts or publication else
              'compute_rendered_attachment_driver' if rendered_samples else 'compute_owner_driver')
    if rendered_samples or indirect_layouts or publication:
        for dependency in ('compute_owner_driver.cpp', 'native_sample_owner_runtime.hpp'):
            path = regular(source / 'scripts' / dependency)
            identities[path] = digest(path)
    else:
        flags.append('-DOPENGPU_OWNER_SAMPLE_JOINT_GEOMETRY_STAGE=1')
        if fragment_buffers:
            flags += ['-DOPENGPU_OWNER_ORDERED_DITHER_STAGE=1', '-DOPENGPU_OWNER_FRAGMENT_BUFFERS_STAGE=1']
        if resource_bounds:
            flags.append('-DOPENGPU_OWNER_RESOURCE_BOUNDS_STAGE=1')
    if sys.platform == 'darwin':
        flags.append('-fbracket-depth=4096')
    executor = link_verilator_program(build, directory, identities, name=driver,
                                     source=source / 'scripts' / (driver + '.cpp'), extra=flags)
    profile = directory / 'compute-profile.json'
    subprocess.run([executor, '--probe-profile', profile], check=True, timeout=180)
    observed = strict_json(profile)
    require(observed.get('ownerProfile') == owner_profile, 'wrong shared compute discovery')
    plain_compute = cases and all(case in PLAIN_COMPUTE_SCHEMAS for case in cases)
    texture = (b'' if plain_compute else
               observe_graphics_capabilities(build, directory, identities, kind='fixed-depth-filtering'))
    extra = (observe_graphics_capabilities(build, directory, identities, kind='indexed-blend')
             if (gles_preflight or gles_resource_draw) in GLES_BLEND_DRAWS or
             gles_color_mask_zero_draw or gles_additive_blend_draw or gles_blend_separate_draw or gles_blend_constant_draw or gles_blend_color_clamp_draw or gles_blend_constant_alpha_draw or gles_blend_inv_constant_color_draw or gles_blend_inv_constant_alpha_draw or gles_blend_dst_color_draw or gles_blend_src_color_draw or gles_blend_inv_src_color_draw or gles_blend_dst_alpha_draw or gles_blend_inv_dst_alpha_draw or gles_blend_src_alpha_fract_draw or
             gles_blend_mask_draw or gles_blend_subtract_draw or gles_blend_depth_draw or gles_blend_depth_scissor_draw or
             gles_invalid_blend_state_draw or
             gles_blend_stencil_draw or gles_blend_alpha_subtract_draw or gles_blend_reverse_alpha_draw or gles_blend_inv_dst_color_draw or gles_blend_src_alpha_saturate_draw or gles_blend_cull_draw or gles_blend_depth_stencil_draw or gles_blend_minmax_draw or gles_blend_alpha_draw or gles_four_attachments_blend_depth_draw or gles_four_attachments_blend_depth_stencil_draw or gles_four_attachments_blend_depth_scissor_draw or gles_four_attachments_independent_blend_draw or gles_four_attachments_independent_blend_depth_stencil_draw or gles_preflight in ('--gles31-additive-blend-draw', '--gles31-blend-separate-draw',
                                '--gles31-blend-constant-draw', '--gles31-blend-color-clamp-draw', '--gles31-blend-constant-alpha-draw', '--gles31-blend-inv-constant-color-draw', '--gles31-blend-inv-constant-alpha-draw', '--gles31-blend-mask-draw', '--gles31-blend-dst-color-draw', '--gles31-blend-src-color-draw', '--gles31-blend-inv-src-color-draw', '--gles31-blend-dst-alpha-draw', '--gles31-blend-inv-dst-alpha-draw', '--gles31-blend-src-alpha-fract-draw',
                                '--gles31-blend-subtract-draw', '--gles31-blend-depth-draw', '--gles31-four-attachments-blend-depth-draw', '--gles31-four-attachments-blend-depth-stencil-draw', '--gles31-four-attachments-blend-depth-scissor-draw', '--gles31-four-attachments-independent-blend-draw', '--gles31-four-attachments-independent-blend-depth-stencil-draw',
                                '--gles31-invalid-blend-state-draw', '--gles31-blend-depth-scissor-draw', '--gles31-blend-alpha-draw', '--gles31-blend-reverse-subtract-draw', '--gles31-blend-minmax-draw', '--gles31-blend-stencil-draw', '--gles31-blend-alpha-subtract-draw', '--gles31-blend-reverse-alpha-draw', '--gles31-blend-inv-dst-color-draw', '--gles31-blend-src-alpha-saturate-draw', '--gles31-blend-cull-draw', '--gles31-blend-depth-stencil-draw', '--gles31-color-mask-zero-draw') else b'')
    # Live draws build their own bridge packet from a fresh sample probe.
    if gles_preflight in ('--gles31-raster-query', '--gles32-geometry-draw', *GLES32_UNIFORM_DRAWS, *GLES32_FRAGMENT_DRAWS,
                         '--gles31-line-guard-band-draw', '--gles31-point-guard-band-draw'):
        extra += observe_graphics_capabilities(build, directory, identities, kind='raster')
    if (gles_preflight or gles_compute or '').startswith('--gles32-'):
        extra += observe_es32_capabilities(build, directory, identities)
    wire = profile_bytes(observed) + (b'' if indirect_layouts else texture)
    profiles = {'profile.bin': wire}
    combined_profile = bool(rendered_samples or indirect_layouts or gles_preflight or gles_live or gles_compute or
                            gles_multisample_texture or gles_cube_texture or gles_cube_array_texture or
                            gles_scissor_draw or gles_scissor_clamp_draw or gles_scissor_empty_draw or gles_scissor_outside_draw or gles_scissor_negative_origin_draw or gles_geometry_draw or gles_es32_geometry_draw or
                            gles_viewport_draw or gles_viewport_negative_draw or gles_viewport_boundary_draw or gles_viewport_min_origin_draw or gles_viewport_clamp_draw or gles_line_draw or gles_line_endpoint_precision_draw or gles_point_draw or gles_point_subpixel_boundary_draw or gles_point_size_clamp_draw or gles_nan_point_size_draw or gles_zero_point_size_draw or gles_point_max_draw or gles_point_sizes_draw or
                            gles_wide_line_draw or gles_invalid_line_width_draw or gles_wide_line_max_draw or gles_polygon_offset_draw or gles_polygon_offset_equal_draw or gles_polygon_offset_subunit_draw or gles_polygon_offset_factor_draw or gles_polygon_offset_units_draw or gles_polygon_offset_stencil_only_bypass_draw or gles_d32f_polygon_offset_draw or gles_polygon_offset_point_bypass_draw or gles_polygon_offset_line_bypass_draw or gles_polygon_offset_no_depth_bypass_draw or gles_polygon_offset_frag_depth_bypass_draw or gles_polygon_offset_positive_draw or gles_polygon_offset_slope_draw or
                            gles_facing_cull_draw or gles_base_vertex_draw or gles_restart_draw or gles_ubyte_restart_draw or gles_ubyte_restart_offset_draw or gles_instanced_restart_draw or gles_uint_restart_draw or gles_uint_restart_offset_draw or gles_instanced_draw or gles_first_vertex_instanced_draw or gles_indexed_instanced_draw or gles_combined_input_draw or gles_divisor_draw or gles_depth_range_draw or gles_depth_range_reversed_draw or gles_depth_range_clamp_draw or gles_vec3_attribute_draw or gles_triangle_fan_draw or gles_offset_attribute_draw or gles_triangle_strip_draw or gles_line_loop_draw or gles_line_strip_draw or gles_first_vertex_draw or gles_vec2_attribute_draw or gles_uint_index_draw or gles_ubyte_index_draw or gles_invalid_index_draw or gles_invalid_instanced_draw or gles_normalized_attribute_draw or gles_offset_normalized_draw or gles_normalized_divisor_draw or gles_mixed_attributes_divisor_draw or gles_offset_normalized_divisor_draw or gles_divisor2_draw or gles_s8_normalized_draw or gles_f16_draw or gles_s8_raw_draw or gles_u8_raw_draw or gles_unorm16_draw or gles_snorm16_draw or gles_s16_raw_draw or gles_u16_raw_draw or gles_u32_raw_draw or gles_s32_raw_draw or gles_unorm32_draw or gles_snorm32_draw or gles_unorm2101010_draw or gles_uint2101010_draw or gles_fixed16_draw or gles_mediump_draw or gles_edge_tie_draw or gles_fragcoord_draw or gles_discard_draw or gles_pointcoord_draw or gles_index_offset_draw or gles_uint_index_offset_draw or gles_indexed_strip_offset_draw or gles_lowp_draw or gles_depth_greater_draw or gles_invalid_depth_state_draw or gles_frontfacing_draw or gles_s32_pure_draw or gles_u32_pure_draw or gles_u16_pure_draw or gles_s16_pure_draw or gles_u8_pure_draw or gles_s8_pure_draw or gles_depth_always_draw or gles_depth_never_draw or gles_depth_notequal_draw or gles_depth_gequal_draw or gles_depth_lequal_draw or gles_depth_equal_draw or gles_depth_write_mask_draw or gles_d24_depth_quantization_draw or gles_color_mask_draw or gles_color_mask_zero_draw or gles_blend_minmax_draw or gles_blend_dst_color_draw or gles_blend_src_color_draw or gles_blend_inv_src_color_draw or gles_blend_dst_alpha_draw or gles_blend_inv_dst_alpha_draw or gles_blend_src_alpha_fract_draw or gles_blend_alpha_subtract_draw or gles_blend_reverse_subtract_draw or gles_blend_reverse_alpha_draw or gles_blend_inv_dst_color_draw or gles_blend_src_alpha_saturate_draw or gles_blend_cull_draw or gles_blend_depth_stencil_draw or gles_blend_alpha_draw or gles_invalid_vertex_binding_draw or gles_invalid_attribute_binding_draw or gles_invalid_attribute_state_draw or gles_additive_blend_draw or gles_blend_separate_draw or gles_blend_constant_draw or gles_blend_color_clamp_draw or gles_blend_constant_alpha_draw or gles_blend_inv_constant_color_draw or gles_blend_inv_constant_alpha_draw or gles_blend_mask_draw or gles_blend_subtract_draw or gles_blend_depth_draw or gles_blend_depth_scissor_draw or gles_stencil_test_draw or gles_stencil_always_draw or gles_stencil_scissor_draw or gles_stencil_lequal_draw or gles_stencil_gequal_draw or gles_stencil_greater_draw or gles_stencil_less_draw or gles_stencil_notequal_draw or gles_invalid_stencil_state_draw or gles_stencil_two_sided_draw or gles_stencil_ops_wrap_draw or gles_blend_stencil_draw or gles_depth_stencil_combo_draw or gles_depth_stencil_scissor_draw or gles_invalid_blend_state_draw or gles_four_attachments_draw or gles_four_attachments_scissor_draw or gles_clip_draw or gles_viewport_scissor_clip_draw or gles_invalid_viewport_scissor_draw or gles_clip_state_combo_draw or gles_line_clip_draw or gles_clip_boundary_draw or gles_line_clip_varying_draw or gles_invalid_clip_state_draw or gles_side_clip_draw or gles_point_clip_draw or gles_perspective_clip_draw or gles_perspective_extreme_varying_draw or gles_perspective_extreme_clip_draw or gles_clip_varying_draw or gles_scissor_clear_draw or gles_scissor_clear_empty_draw or gles_scissor_outside_clear_draw or gles_cull_front_draw or gles_cull_front_cw_draw or gles_invalid_cull_state_draw or gles_flat_varying_draw or gles_flat_multi_draw or gles_flat_clip_draw or gles_cull_back_draw or gles_cull_front_back_draw or gles_uniform_block_draw or gles_vertex_uniform_block_draw or gles_ubo_alias_limit_draw or gles_full_resource_combo_draw or gles_four_attachments_blend_depth_draw or gles_four_attachments_blend_depth_stencil_draw or gles_four_attachments_blend_depth_scissor_draw or gles_four_attachments_independent_blend_draw or gles_four_attachments_independent_blend_depth_stencil_draw)
    if combined_profile or any(case in CHECKED_GATHER_ATTACHMENT_CASES for case in cases):
        sample_profile = directory / 'sample-profile.json'
        subprocess.run([sample_executor, '--probe-sample-profile', sample_profile], check=True, timeout=180)
        sample_observed = strict_json(regular(sample_profile))
        attachment = sample_profile_bytes(sample_observed, owner_profile=owner_profile)
        require(observed['words'] == sample_observed['words'] and
                observed['registers'][:5] == sample_observed['registers'],
                'compute and sample discovery disagree on the shared DUT')
        profiles['attachment-profile.bin'] = wire + attachment
    if combined_profile:
        joint = strict_json(regular(build / 'profile.json'))
        profiles['graphics-profile.bin'] = bridge_profile_bytes(
            sample_observed, owner_profile=owner_profile, joint_profile=joint) + texture + extra
    for name, profile in profiles.items():
        atomic(directory / name, profile)
        identities[directory / name] = digest(directory / name)
    if gles_preflight or gles_live or gles_compute or gles_multisample_texture or gles_cube_texture or gles_cube_array_texture or \
            gles_scissor_draw or gles_scissor_clamp_draw or gles_scissor_empty_draw or gles_scissor_outside_draw or gles_scissor_negative_origin_draw or gles_geometry_draw or gles_es32_geometry_draw or gles_viewport_draw or gles_viewport_negative_draw or gles_viewport_boundary_draw or gles_viewport_min_origin_draw or gles_viewport_clamp_draw or \
            gles_line_draw or gles_line_endpoint_precision_draw or gles_point_draw or gles_point_subpixel_boundary_draw or gles_point_size_clamp_draw or gles_nan_point_size_draw or gles_zero_point_size_draw or gles_point_max_draw or gles_point_sizes_draw or gles_wide_line_draw or gles_invalid_line_width_draw or gles_wide_line_max_draw or gles_polygon_offset_draw or gles_polygon_offset_equal_draw or gles_polygon_offset_subunit_draw or gles_polygon_offset_factor_draw or gles_polygon_offset_units_draw or gles_polygon_offset_stencil_only_bypass_draw or gles_d32f_polygon_offset_draw or gles_polygon_offset_point_bypass_draw or gles_polygon_offset_line_bypass_draw or gles_polygon_offset_no_depth_bypass_draw or gles_polygon_offset_frag_depth_bypass_draw or gles_polygon_offset_positive_draw or gles_polygon_offset_slope_draw or gles_facing_cull_draw or gles_base_vertex_draw or gles_restart_draw or gles_ubyte_restart_draw or gles_ubyte_restart_offset_draw or gles_instanced_restart_draw or gles_uint_restart_draw or gles_uint_restart_offset_draw or gles_instanced_draw or gles_first_vertex_instanced_draw or gles_indexed_instanced_draw or gles_combined_input_draw or gles_divisor_draw or gles_depth_range_draw or gles_depth_range_reversed_draw or gles_depth_range_clamp_draw or gles_vec3_attribute_draw or gles_triangle_fan_draw or gles_offset_attribute_draw or gles_triangle_strip_draw or gles_line_loop_draw or gles_line_strip_draw or gles_first_vertex_draw or gles_vec2_attribute_draw or gles_uint_index_draw or gles_ubyte_index_draw or gles_invalid_index_draw or gles_invalid_instanced_draw or gles_normalized_attribute_draw or gles_offset_normalized_draw or gles_normalized_divisor_draw or gles_mixed_attributes_divisor_draw or gles_offset_normalized_divisor_draw or gles_divisor2_draw or gles_s8_normalized_draw or gles_f16_draw or gles_s8_raw_draw or gles_u8_raw_draw or gles_unorm16_draw or gles_snorm16_draw or gles_s16_raw_draw or gles_u16_raw_draw or gles_u32_raw_draw or gles_s32_raw_draw or gles_unorm32_draw or gles_snorm32_draw or gles_unorm2101010_draw or gles_uint2101010_draw or gles_fixed16_draw or gles_mediump_draw or gles_edge_tie_draw or gles_fragcoord_draw or gles_discard_draw or gles_pointcoord_draw or gles_index_offset_draw or gles_uint_index_offset_draw or gles_indexed_strip_offset_draw or gles_lowp_draw or gles_depth_greater_draw or gles_invalid_depth_state_draw or gles_frontfacing_draw or gles_s32_pure_draw or gles_u32_pure_draw or gles_u16_pure_draw or gles_s16_pure_draw or gles_u8_pure_draw or gles_s8_pure_draw or gles_depth_always_draw or gles_depth_never_draw or gles_depth_notequal_draw or gles_depth_gequal_draw or gles_depth_lequal_draw or gles_depth_equal_draw or gles_depth_write_mask_draw or gles_d24_depth_quantization_draw or gles_color_mask_draw or gles_color_mask_zero_draw or gles_blend_minmax_draw or gles_blend_dst_color_draw or gles_blend_src_color_draw or gles_blend_inv_src_color_draw or gles_blend_dst_alpha_draw or gles_blend_inv_dst_alpha_draw or gles_blend_src_alpha_fract_draw or gles_blend_alpha_subtract_draw or gles_blend_reverse_subtract_draw or gles_blend_reverse_alpha_draw or gles_blend_inv_dst_color_draw or gles_blend_src_alpha_saturate_draw or gles_blend_cull_draw or gles_blend_depth_stencil_draw or gles_blend_alpha_draw or gles_invalid_vertex_binding_draw or gles_invalid_attribute_binding_draw or gles_invalid_attribute_state_draw or gles_additive_blend_draw or gles_blend_separate_draw or gles_blend_constant_draw or gles_blend_color_clamp_draw or gles_blend_constant_alpha_draw or gles_blend_inv_constant_color_draw or gles_blend_inv_constant_alpha_draw or gles_blend_mask_draw or gles_blend_subtract_draw or gles_blend_depth_draw or gles_blend_depth_scissor_draw or gles_stencil_test_draw or gles_stencil_always_draw or gles_stencil_scissor_draw or gles_stencil_lequal_draw or gles_stencil_gequal_draw or gles_stencil_greater_draw or gles_stencil_less_draw or gles_stencil_notequal_draw or gles_invalid_stencil_state_draw or gles_stencil_two_sided_draw or gles_stencil_ops_wrap_draw or gles_blend_stencil_draw or gles_depth_stencil_combo_draw or gles_depth_stencil_scissor_draw or gles_invalid_blend_state_draw or gles_four_attachments_draw or gles_four_attachments_scissor_draw or gles_clip_draw or gles_viewport_scissor_clip_draw or gles_invalid_viewport_scissor_draw or gles_clip_state_combo_draw or gles_line_clip_draw or gles_clip_boundary_draw or gles_line_clip_varying_draw or gles_invalid_clip_state_draw or gles_side_clip_draw or gles_point_clip_draw or gles_perspective_clip_draw or gles_perspective_extreme_varying_draw or gles_perspective_extreme_clip_draw or gles_clip_varying_draw or gles_scissor_clear_draw or gles_scissor_clear_empty_draw or gles_scissor_outside_clear_draw or gles_cull_front_draw or gles_cull_front_cw_draw or gles_invalid_cull_state_draw or gles_flat_varying_draw or gles_flat_multi_draw or gles_flat_clip_draw or gles_cull_back_draw or gles_cull_front_back_draw or gles_uniform_block_draw or gles_vertex_uniform_block_draw or gles_ubo_alias_limit_draw or gles_full_resource_combo_draw or gles_four_attachments_blend_depth_draw or gles_four_attachments_blend_depth_stencil_draw or gles_four_attachments_blend_depth_scissor_draw or gles_four_attachments_independent_blend_draw or gles_four_attachments_independent_blend_depth_stencil_draw:
        mode = gles_preflight or gles_compute or gles_resource_draw or ('--gles31-sampler-array' if gles_sampler_array else
                                  '--gles31-runtime-gather' if gles_runtime_gather else
                                  '--gles31-multisample-texture-fetch' if gles_multisample_texture else
                                  '--gles31-cube-texture-fetch' if gles_cube_texture else
                                  '--gles31-cube-array-texture-fetch' if gles_cube_array_texture else
                                  '--gles32-geometry-draw' if gles_es32_geometry_draw else
                                  '--gles31-geometry-draw' if gles_geometry_draw else
                                  '--gles31-point-draw' if gles_point_draw else
                                  '--gles31-point-subpixel-boundary-draw' if gles_point_subpixel_boundary_draw else
                                  '--gles31-point-size-clamp-draw' if gles_point_size_clamp_draw else
                                  '--gles31-nan-point-size-draw' if gles_nan_point_size_draw else
                                  '--gles31-zero-point-size-draw' if gles_zero_point_size_draw else
                                  '--gles31-point-max-draw' if gles_point_max_draw else
                                  '--gles31-point-sizes-draw' if gles_point_sizes_draw else
                                  '--gles31-first-vertex-draw' if gles_first_vertex_draw else
                                  '--gles31-line-strip-draw' if gles_line_strip_draw else
                                  '--gles31-line-loop-draw' if gles_line_loop_draw else
                                  '--gles31-triangle-strip-draw' if gles_triangle_strip_draw else
                                  '--gles31-offset-attribute-draw' if gles_offset_attribute_draw else
                                  '--gles31-triangle-fan-draw' if gles_triangle_fan_draw else
                                  '--gles31-full-resource-combo-draw' if gles_full_resource_combo_draw else
                                  '--gles31-vertex-uniform-block-draw' if gles_vertex_uniform_block_draw else
                                  '--gles31-ubo-alias-limit-draw' if gles_ubo_alias_limit_draw else
                                  '--gles31-uniform-block-draw' if gles_uniform_block_draw else
                                  '--gles31-depth-equal-draw' if gles_depth_equal_draw else
                                  '--gles31-depth-write-mask-draw' if gles_depth_write_mask_draw else
                                  '--gles31-d24-depth-quantization-draw' if gles_d24_depth_quantization_draw else
                                  '--gles31-color-mask-draw' if gles_color_mask_draw else
                                  '--gles31-color-mask-zero-draw' if gles_color_mask_zero_draw else
                                  '--gles31-blend-minmax-draw' if gles_blend_minmax_draw else
                                  '--gles31-blend-dst-color-draw' if gles_blend_dst_color_draw else
                                  '--gles31-blend-src-color-draw' if gles_blend_src_color_draw else
                                  '--gles31-blend-inv-src-color-draw' if gles_blend_inv_src_color_draw else
                                  '--gles31-blend-dst-alpha-draw' if gles_blend_dst_alpha_draw else
                                  '--gles31-blend-inv-dst-alpha-draw' if gles_blend_inv_dst_alpha_draw else
                                  '--gles31-blend-src-alpha-fract-draw' if gles_blend_src_alpha_fract_draw else
                                  '--gles31-blend-alpha-subtract-draw' if gles_blend_alpha_subtract_draw else
                                  '--gles31-blend-reverse-subtract-draw' if gles_blend_reverse_subtract_draw else
                                  '--gles31-blend-reverse-alpha-draw' if gles_blend_reverse_alpha_draw else
                                  '--gles31-blend-inv-dst-color-draw' if gles_blend_inv_dst_color_draw else
                                  '--gles31-blend-src-alpha-saturate-draw' if gles_blend_src_alpha_saturate_draw else
                                  '--gles31-blend-cull-draw' if gles_blend_cull_draw else
                                  '--gles31-blend-depth-stencil-draw' if gles_blend_depth_stencil_draw else
                                  '--gles31-blend-alpha-draw' if gles_blend_alpha_draw else
                                  '--gles31-invalid-vertex-binding-draw' if gles_invalid_vertex_binding_draw else
                                  '--gles31-invalid-attribute-binding-draw' if gles_invalid_attribute_binding_draw else
                                  '--gles31-invalid-attribute-state-draw' if gles_invalid_attribute_state_draw else
                                  '--gles31-additive-blend-draw' if gles_additive_blend_draw else
                                  '--gles31-blend-separate-draw' if gles_blend_separate_draw else
                                  '--gles31-blend-constant-draw' if gles_blend_constant_draw else
                                  '--gles31-blend-color-clamp-draw' if gles_blend_color_clamp_draw else
                                  '--gles31-blend-constant-alpha-draw' if gles_blend_constant_alpha_draw else
                                  '--gles31-blend-inv-constant-color-draw' if gles_blend_inv_constant_color_draw else
                                  '--gles31-blend-inv-constant-alpha-draw' if gles_blend_inv_constant_alpha_draw else
                                  '--gles31-blend-mask-draw' if gles_blend_mask_draw else
                                  '--gles31-blend-subtract-draw' if gles_blend_subtract_draw else
                                  '--gles31-blend-depth-draw' if gles_blend_depth_draw else
                                  '--gles31-blend-depth-scissor-draw' if gles_blend_depth_scissor_draw else
                                  '--gles31-stencil-test-draw' if gles_stencil_test_draw else
                                  '--gles31-stencil-always-draw' if gles_stencil_always_draw else
                                  '--gles31-stencil-scissor-draw' if gles_stencil_scissor_draw else
                                  '--gles31-stencil-lequal-draw' if gles_stencil_lequal_draw else
                                  '--gles31-stencil-gequal-draw' if gles_stencil_gequal_draw else
                                  '--gles31-stencil-greater-draw' if gles_stencil_greater_draw else
                                  '--gles31-stencil-less-draw' if gles_stencil_less_draw else
                                  '--gles31-stencil-notequal-draw' if gles_stencil_notequal_draw else
                                  '--gles31-invalid-stencil-state-draw' if gles_invalid_stencil_state_draw else
                                  '--gles31-stencil-two-sided-draw' if gles_stencil_two_sided_draw else
                                  '--gles31-stencil-ops-wrap-draw' if gles_stencil_ops_wrap_draw else
                                  '--gles31-blend-stencil-draw' if gles_blend_stencil_draw else
                                  '--gles31-depth-stencil-combo-draw' if gles_depth_stencil_combo_draw else
                                  '--gles31-depth-stencil-scissor-draw' if gles_depth_stencil_scissor_draw else
                                  '--gles31-invalid-blend-state-draw' if gles_invalid_blend_state_draw else
                                  '--gles31-four-attachments-draw' if gles_four_attachments_draw else
                                  '--gles31-four-attachments-scissor-draw' if gles_four_attachments_scissor_draw else
                                  '--gles31-four-attachments-blend-depth-draw' if gles_four_attachments_blend_depth_draw else
                                  '--gles31-four-attachments-blend-depth-stencil-draw' if gles_four_attachments_blend_depth_stencil_draw else
                                  '--gles31-four-attachments-blend-depth-scissor-draw' if gles_four_attachments_blend_depth_scissor_draw else
                                  '--gles31-four-attachments-independent-blend-draw' if gles_four_attachments_independent_blend_draw else
                                  '--gles31-four-attachments-independent-blend-depth-stencil-draw' if gles_four_attachments_independent_blend_depth_stencil_draw else
                                  '--gles31-clip-draw' if gles_clip_draw else
                                  '--gles31-viewport-scissor-clip-draw' if gles_viewport_scissor_clip_draw else
                                  '--gles31-invalid-viewport-scissor-draw' if gles_invalid_viewport_scissor_draw else
                                  '--gles31-clip-state-combo-draw' if gles_clip_state_combo_draw else
                                  '--gles31-line-clip-draw' if gles_line_clip_draw else
                                  '--gles31-clip-boundary-draw' if gles_clip_boundary_draw else
                                  '--gles31-line-clip-varying-draw' if gles_line_clip_varying_draw else
                                  '--gles31-invalid-clip-state-draw' if gles_invalid_clip_state_draw else
                                  '--gles31-side-clip-draw' if gles_side_clip_draw else
                                  '--gles31-point-clip-draw' if gles_point_clip_draw else
                                  '--gles31-perspective-clip-draw' if gles_perspective_clip_draw else
                                  '--gles31-perspective-extreme-varying-draw' if gles_perspective_extreme_varying_draw else
                                  '--gles31-perspective-extreme-clip-draw' if gles_perspective_extreme_clip_draw else
                                  '--gles31-clip-varying-draw' if gles_clip_varying_draw else
                                  '--gles31-scissor-clear-draw' if gles_scissor_clear_draw else
                                  '--gles31-scissor-clear-empty-draw' if gles_scissor_clear_empty_draw else
                                  '--gles31-scissor-outside-clear-draw' if gles_scissor_outside_clear_draw else
                                  '--gles31-cull-front-draw' if gles_cull_front_draw else
                                  '--gles31-cull-front-cw-draw' if gles_cull_front_cw_draw else
                                  '--gles31-invalid-cull-state-draw' if gles_invalid_cull_state_draw else
                                  '--gles31-flat-varying-draw' if gles_flat_varying_draw else
                                  '--gles31-flat-multi-draw' if gles_flat_multi_draw else
                                  '--gles31-flat-clip-draw' if gles_flat_clip_draw else
                                  '--gles31-cull-back-draw' if gles_cull_back_draw else
                                  '--gles31-cull-front-back-draw' if gles_cull_front_back_draw else
                                  '--gles31-depth-lequal-draw' if gles_depth_lequal_draw else
                                  '--gles31-depth-gequal-draw' if gles_depth_gequal_draw else
                                  '--gles31-depth-notequal-draw' if gles_depth_notequal_draw else
                                  '--gles31-depth-never-draw' if gles_depth_never_draw else
                                  '--gles31-depth-always-draw' if gles_depth_always_draw else
                                  '--gles31-depth-greater-draw' if gles_depth_greater_draw else
                                  '--gles31-invalid-depth-state-draw' if gles_invalid_depth_state_draw else
                                  '--gles31-s8-pure-draw' if gles_s8_pure_draw else
                                  '--gles31-u8-pure-draw' if gles_u8_pure_draw else
                                  '--gles31-s16-pure-draw' if gles_s16_pure_draw else
                                  '--gles31-u16-pure-draw' if gles_u16_pure_draw else
                                  '--gles31-u32-pure-draw' if gles_u32_pure_draw else
                                  '--gles31-s32-pure-draw' if gles_s32_pure_draw else
                                  '--gles31-frontfacing-draw' if gles_frontfacing_draw else
                                  '--gles31-lowp-draw' if gles_lowp_draw else
                                  '--gles31-index-offset-draw' if gles_index_offset_draw else
                                  '--gles31-uint-index-offset-draw' if gles_uint_index_offset_draw else
                                  '--gles31-indexed-strip-offset-draw' if gles_indexed_strip_offset_draw else
                                  '--gles31-pointcoord-draw' if gles_pointcoord_draw else
                                  '--gles31-discard-draw' if gles_discard_draw else
                                  '--gles31-fragcoord-draw' if gles_fragcoord_draw else
                                  '--gles31-edge-tie-draw' if gles_edge_tie_draw else
                                  '--gles31-mediump-draw' if gles_mediump_draw else
                                  '--gles31-fixed16-draw' if gles_fixed16_draw else
                                  '--gles31-uint2101010-draw' if gles_uint2101010_draw else
                                  '--gles31-unorm2101010-draw' if gles_unorm2101010_draw else
                                  '--gles31-snorm32-draw' if gles_snorm32_draw else
                                  '--gles31-unorm32-draw' if gles_unorm32_draw else
                                  '--gles31-s32-raw-draw' if gles_s32_raw_draw else
                                  '--gles31-u32-raw-draw' if gles_u32_raw_draw else
                                  '--gles31-u16-raw-draw' if gles_u16_raw_draw else
                                  '--gles31-s16-raw-draw' if gles_s16_raw_draw else
                                  '--gles31-snorm16-draw' if gles_snorm16_draw else
                                  '--gles31-unorm16-draw' if gles_unorm16_draw else
                                  '--gles31-u8-raw-draw' if gles_u8_raw_draw else
                                  '--gles31-s8-raw-draw' if gles_s8_raw_draw else
                                  '--gles31-f16-draw' if gles_f16_draw else
                                  '--gles31-s8-normalized-draw' if gles_s8_normalized_draw else
                                  '--gles31-divisor2-draw' if gles_divisor2_draw else
                                  '--gles31-normalized-attribute-draw' if gles_normalized_attribute_draw else
                                  '--gles31-offset-normalized-draw' if gles_offset_normalized_draw else
                                  '--gles31-normalized-divisor-draw' if gles_normalized_divisor_draw else
                                  '--gles31-mixed-attributes-divisor-draw' if gles_mixed_attributes_divisor_draw else
                                  '--gles31-offset-normalized-divisor-draw' if gles_offset_normalized_divisor_draw else
                                  '--gles31-ubyte-index-draw' if gles_ubyte_index_draw else
                                  '--gles31-invalid-index-draw' if gles_invalid_index_draw else
                                  '--gles31-invalid-instanced-draw' if gles_invalid_instanced_draw else
                                  '--gles31-uint-index-draw' if gles_uint_index_draw else
                                  '--gles31-vec2-attribute-draw' if gles_vec2_attribute_draw else
                                  '--gles31-vec3-attribute-draw' if gles_vec3_attribute_draw else
                                  '--gles31-depth-range-draw' if gles_depth_range_draw else
                                  '--gles31-depth-range-reversed-draw' if gles_depth_range_reversed_draw else
                                  '--gles31-depth-range-clamp-draw' if gles_depth_range_clamp_draw else
                                  '--gles31-divisor-draw' if gles_divisor_draw else
                                  '--gles31-instanced-draw' if gles_instanced_draw else
                                  '--gles31-first-vertex-instanced-draw' if gles_first_vertex_instanced_draw else
                                  '--gles31-indexed-instanced-draw' if gles_indexed_instanced_draw else
                                  '--gles31-combined-input-draw' if gles_combined_input_draw else
                                  '--gles31-restart-draw' if gles_restart_draw else
                                  '--gles31-ubyte-restart-draw' if gles_ubyte_restart_draw else
                                  '--gles31-ubyte-restart-offset-draw' if gles_ubyte_restart_offset_draw else
                                  '--gles31-instanced-restart-draw' if gles_instanced_restart_draw else
                                  '--gles31-uint-restart-draw' if gles_uint_restart_draw else
                                  '--gles31-uint-restart-offset-draw' if gles_uint_restart_offset_draw else
                                  '--gles31-base-vertex-draw' if gles_base_vertex_draw else
                                  '--gles31-facing-cull-draw' if gles_facing_cull_draw else
                                  '--gles31-polygon-offset-draw' if gles_polygon_offset_draw else
                                  '--gles31-polygon-offset-equal-draw' if gles_polygon_offset_equal_draw else
                                  '--gles31-polygon-offset-subunit-draw' if gles_polygon_offset_subunit_draw else
                                  '--gles31-polygon-offset-factor-draw' if gles_polygon_offset_factor_draw else
                                  '--gles31-d32f-polygon-offset-draw' if gles_d32f_polygon_offset_draw else
                                  '--gles31-polygon-offset-point-bypass-draw' if gles_polygon_offset_point_bypass_draw else
                                  '--gles31-polygon-offset-line-bypass-draw' if gles_polygon_offset_line_bypass_draw else
                                  '--gles31-polygon-offset-no-depth-bypass-draw' if gles_polygon_offset_no_depth_bypass_draw else
                                  '--gles31-polygon-offset-frag-depth-bypass-draw' if gles_polygon_offset_frag_depth_bypass_draw else
                                  '--gles31-polygon-offset-units-draw' if gles_polygon_offset_units_draw else
                                  '--gles31-polygon-offset-stencil-only-bypass-draw' if gles_polygon_offset_stencil_only_bypass_draw else
                                  '--gles31-polygon-offset-positive-draw' if gles_polygon_offset_positive_draw else
                                  '--gles31-polygon-offset-slope-draw' if gles_polygon_offset_slope_draw else
                                  '--gles31-wide-line-draw' if gles_wide_line_draw else
                                  '--gles31-invalid-line-width-draw' if gles_invalid_line_width_draw else
                                  '--gles31-wide-line-max-draw' if gles_wide_line_max_draw else
                                  '--gles31-line-draw' if gles_line_draw else
                                  '--gles31-line-endpoint-precision-draw' if gles_line_endpoint_precision_draw else
                                  '--gles31-viewport-draw' if gles_viewport_draw else
                                  '--gles31-viewport-negative-draw' if gles_viewport_negative_draw else
                                  '--gles31-viewport-boundary-draw' if gles_viewport_boundary_draw else
                                  '--gles31-viewport-min-origin-draw' if gles_viewport_min_origin_draw else
                                  '--gles31-viewport-clamp-draw' if gles_viewport_clamp_draw else
                                  '--gles31-scissor-draw' if gles_scissor_draw else
                                  '--gles31-scissor-clamp-draw' if gles_scissor_clamp_draw else
                                  '--gles31-scissor-empty-draw' if gles_scissor_empty_draw else
                                  '--gles31-scissor-outside-draw' if gles_scissor_outside_draw else
                                  '--gles31-scissor-negative-origin-draw' if gles_scissor_negative_origin_draw else
                                  '--gles31-combined-textures')
        replay_public_gles(gpu, source, directory, image, timeout, identities, mode, dut if gles_live else None,
                           (executor, observed) if gles_compute else None, reset_peer=reset_peer, hold_patch_fetch=hold_patch_fetch)
        return
    if rendered_samples:
        replay_rendered(gpu, source, directory, image, timeout, executor, identities, sample_observed,
                        observed, rendered_samples)
        return
    if indirect_layouts:
        replay_indirect(gpu, source, directory, image, timeout, executor, identities, sample_observed,
                        observed, indirect_layouts, public_gl=public_gl_indirect)
        return
    for index, case in enumerate(cases):
        check_inputs(identities)
        name = 'attachment-profile.bin' if case in CHECKED_GATHER_ATTACHMENT_CASES else 'profile.bin'
        replay_case(gpu, source, directory, image, timeout, case, name, profiles[name], executor, identities,
                    prepare=index == 0)


def replay_gallium_framebuffer(gpu, source, directory, dut, image, timeout, cases, *, preflight=False, rgb=False, arithmetic=None):
    """Run protected resolves, indexed RGB or integer arithmetic draws on the shared sample owner."""
    from native_sample_owner_controller import main as sample_replay

    build = dut / 'verilator'
    bounds = bool(arithmetic)
    executor, identities, _, sample = verilator_qualification(build, dut / 'rtl', ordered_dither=bounds,
                                                              fragment_buffers=bounds, resource_bounds=bounds)
    require(sample and strict_json(regular(build / 'generation.json')).get('joint_sample_inputs') is True,
            'Gallium framebuffer replay requires shared GSS6/GJP6')
    name = f'gpu-{directory.name}-resolve'
    container = producer_container(gpu, source, directory, image, name, timeout)
    try:
        subprocess.run(container + ['python3', '-B', '/source/scripts/test_native_five.py',
                       '--joint-geometry-producer', '--geometry-pixel-mask', '--sanitize', '--build', '/replay/build'],
                       check=True, timeout=timeout)
        producer_binary = regular(directory / 'build/native-five-geometry')
        identities[producer_binary] = digest(producer_binary)
        if arithmetic:
            from test_gallium_compute_control_flow import write_arithmetic_graphics_sources
            shaders = directory / 'shaders'
            write_arithmetic_graphics_sources(shaders)
            for path in shaders.glob('*/*/*'):
                identities[regular(path)] = digest(path)
            container[container.index(f'{directory}:/replay:rw')] = f'{directory}:/replay:ro'
            container[-1:-1] = ['-v', '{ipc}:{ipc}:rw']
            for case in arithmetic:
                for stage in ('vertex', 'fragment'):
                    check_inputs(identities)
                    bridge = directory / f'{stage}-{case}-bridge.json'
                    draw = ['/replay/build/native-five-geometry', '--sample-integer-bitfields', stage,
                            f'/replay/shaders/{stage}/{case}', '{ipc}/profile.bin', '{ipc}']
                    atomic(bridge, json.dumps(container + draw).encode() + b'\n')
                    sample_replay(['--gallium-integer-arithmetic', stage, case, '--executor', str(executor),
                                   '--executor-qualification', str(build / 'executor.json'),
                                   '--joint-verilator-rtl', str(dut / 'rtl'), '--bridge-command', str(bridge),
                                   '--bridge-container-name', name, '--timeout', str(timeout)])
                    check_inputs(identities)
            return
        probe = directory / 'sample-profile.json'
        subprocess.run([executor, '--probe-sample-profile', probe], check=True, timeout=timeout)
        profile = directory / 'sample-profile.bin'
        packet = bridge_profile_bytes(strict_json(probe), owner_profile=SAMPLE_JOINT_GEOMETRY_PROFILE,
                                      joint_profile=strict_json(regular(build / 'profile.json')))
        if any(case in ('d32f', 'd32fs8') for case in cases):
            packet += observe_graphics_capabilities(build, directory, identities, kind='fixed-depth-filtering')
        atomic(profile, packet)
        identities[profile] = digest(profile)
        container[container.index(f'{directory}:/replay:rw')] = f'{directory}:/replay:ro'
        if rgb:
            check_inputs(identities)
            draw = ['/replay/build/native-five-geometry', '--gallium-typed-rgb',
                    '/source/userspace/tests/native_sample_essl']
            subprocess.run(container + draw + ['/replay/sample-profile.bin'], check=True, timeout=timeout)
            check_inputs(identities)
            container[-1:-1] = ['-v', '{ipc}:{ipc}:rw']
            bridge = directory / 'rgb-bridge.json'
            atomic(bridge, json.dumps(container + draw + ['{ipc}/profile.bin', '{ipc}']).encode() + b'\n')
            sample_replay(['--gallium-typed-rgb', '--executor', str(executor),
                           '--executor-qualification', str(build / 'executor.json'),
                           '--joint-verilator-rtl', str(dut / 'rtl'), '--bridge-command', str(bridge),
                           '--bridge-container-name', name, '--timeout', str(timeout)])
            check_inputs(identities)
            return
        for case in cases:
            check_inputs(identities)
            subprocess.run(container + ['/replay/build/native-five-geometry', '--sample-resolve-preflight',
                                        '/replay/sample-profile.bin', case], check=True, timeout=timeout)
        if preflight:
            for samples in ('2', '4'):
                check_inputs(identities)
                subprocess.run(container + ['/replay/build/native-five-geometry', '--sample-color-resolves-preflight',
                                            '/replay/sample-profile.bin', samples], check=True, timeout=timeout)
            check_inputs(identities)
            subprocess.run(container + ['/replay/build/native-five-geometry', '--sample-draw-preflight',
                                        '/source/userspace/tests/native_sample_essl', '/replay/sample-profile.bin'],
                           check=True, timeout=timeout)
            check_inputs(identities)
            print(f'Gallium draw and {len(cases)} resolve cases passed protected admission (CPU only)')
            return
        container[-1:-1] = ['-v', '{ipc}:{ipc}:rw']
        for case in cases:
            check_inputs(identities)
            bridge = directory / f'{case}-bridge.json'
            argv = container + ['/replay/build/native-five-geometry', '--sample-resolve-live',
                                '{ipc}/profile.bin', '{ipc}', case]
            atomic(bridge, json.dumps(argv).encode() + b'\n')
            sample_replay(['--gallium-resolve', case, '--executor', str(executor),
                           '--executor-qualification', str(build / 'executor.json'),
                           '--joint-verilator-rtl', str(dut / 'rtl'), '--bridge-command', str(bridge),
                           '--bridge-container-name', name, '--timeout', str(timeout)])
            check_inputs(identities)
    finally:
        remove_container(name)


def replay_public_gles(gpu, source, directory, image, timeout, identities, mode, dut, compute, *, mrt_groups=(), reset_peer=None, hold_patch_fetch=None):
    name = f'gpu-{directory.name}-gles'
    container = producer_container(gpu, source, directory, image, name, timeout, public_gl=True)
    try:
        subprocess.run(container + ['python3', '-B', '/source/scripts/test_native_five.py',
            '--public-gl-vertex-producer', '--rendered-attachment-compute', '--sanitize', '--build', '/replay/build'],
            check=True, timeout=timeout)
        for binary in ('native-gl-vertex', 'libopengpu-compute-fixture.so'):
            path = regular(directory / 'build' / binary)
            identities[path] = digest(path)
        check_inputs(identities)
        # Keep the linked program and original GL calls identical. Only the
        # controller selects which uniform line receives the physical error.
        producer_mode = '--gles32-ubo-fault-draw' if mode in GLES32_SELECTOR_FAULTS else mode
        if mode in GLES32_PATCH_FETCHES:
            producer_mode = ('--gles32-vertex-fault-draw' if mode == '--gles32-vs-fetch-fault-draw'
                             else '--gles32-patch-fetch-fault-draw')
        # Only the AXI fault target changes. Keep the GLES workload identical.
        producer_mode = producer_mode.replace('-image-fetch-recovery', '-image-recovery')
        for suffix in ENTRY_WATCHDOGS:
            producer_mode = producer_mode.replace(suffix, '-image-watchdog')
        producer_mode = producer_mode.replace('-image-write-watchdog', '-image-watchdog')
        for suffix in WALK_RECOVERY:
            producer_mode = producer_mode.replace(suffix, '-image-gdf-recovery')
        executable = ['/replay/build/native-gl-vertex', producer_mode]
        profiles = ['/replay/graphics-profile.bin', '/replay/attachment-profile.bin']
        if mode in GLES_RENDERED_DEPTH:
            bits, comparison = GLES_RENDERED_DEPTH[mode]
            executable = [executable[0], '--gles31-depth-texture', comparison, f'd{bits}']
        if dut:
            from native_sample_owner_controller import main as sample_replay

            container[container.index(f'{directory}:/replay:rw')] = f'{directory}:/replay:ro'
            if mode == '--vertex-feedback-live':
                from native_vertex_feedback import replay_vertex_feedback
                return replay_vertex_feedback(dut / 'verilator', directory, container, timeout, identities)
            container[-1:-1] = ['-v', '{ipc}:{ipc}:rw']
            if mrt_groups or mode in ('--multisample-dither-gles', '--attachmentless-live'):
                build = dut / 'verilator'
                ipc = ['{ipc}/profile.bin', '{ipc}']
                if mrt_groups:
                    cases = [(f'mrt-{group}', executable + [str(group)] + ipc, ['--public-gles-typed-mrt', str(group)])
                             for group in mrt_groups]
                elif mode == '--attachmentless-live':
                    cases = [(f'visibility-{samples}', executable + ipc + ['2', samples],
                              ['--public-gl-attachmentless', '--attachmentless-layers', '2', '--samples', samples])
                             for samples in ('1', '2', '4')]
                else:
                    cases = [(case, [executable[0], option, '4'] + ipc, ['--public-gles-multisample-dither', case])
                             for case, option in (('dither-off', '--multisample-dither-off-gles'), ('dither-on', mode))]
                for name_suffix, command, options in cases:
                    check_inputs(identities)
                    bridge = directory / f'{name_suffix}-bridge.json'
                    argv = container + command
                    atomic(bridge, json.dumps(argv).encode() + b'\n')
                    sample_replay([*options,
                                   '--executor', str(build / 'model/native_product_driver'),
                                   '--executor-qualification', str(build / 'executor.json'),
                                   '--joint-verilator-rtl', str(dut / 'rtl'), '--bridge-command', str(bridge),
                                   '--bridge-container-name', name, '--timeout', str(timeout)])
                check_inputs(identities)
                return
            bridge = directory / 'gles-texture-bridge.json'
            session = '{ipc}/joint/session' if mode in (
                '--gles31-geometry-draw', '--gles32-geometry-draw', *GLES32_JOINT_DRAWS) else '{ipc}'
            bridge_args = ['{ipc}/profile.bin', *profiles[1:], session]
            if reset_peer:
                bridge_args.append(reset_peer)
            atomic(bridge, json.dumps(container + executable + bridge_args).encode() + b'\n')
            build = dut / 'verilator'
            controller_mode = ('--public-gles31-sampler-array' if mode == '--gles31-sampler-array' else
                               '--public-gles31-runtime-gather' if mode == '--gles31-runtime-gather' else
                               '--public-gles31-multisample-texture-fetch'
                               if mode == '--gles31-multisample-texture-fetch' else
                               '--public-gles31-cube-texture-fetch'
                               if mode == '--gles31-cube-texture-fetch' else
                               '--public-gles31-cube-array-texture-fetch'
                               if mode == '--gles31-cube-array-texture-fetch' else
                               '--public-' + mode[2:]
                               if mode in GLES32_JOINT_DRAWS else
                               '--public-gles32-geometry-draw'
                               if mode == '--gles32-geometry-draw' else
                               '--public-gles31-geometry-draw'
                               if mode == '--gles31-geometry-draw' else
                               '--public-gles31-point-draw'
                               if mode == '--gles31-point-draw' else
                               '--public-gles31-point-subpixel-boundary-draw'
                               if mode == '--gles31-point-subpixel-boundary-draw' else
                               '--public-gles31-point-size-clamp-draw'
                               if mode == '--gles31-point-size-clamp-draw' else
                               '--public-gles31-nan-point-size-draw'
                               if mode == '--gles31-nan-point-size-draw' else
                               '--public-gles31-zero-point-size-draw'
                               if mode == '--gles31-zero-point-size-draw' else
                               '--public-gles31-point-max-draw'
                               if mode == '--gles31-point-max-draw' else
                               '--public-gles31-point-sizes-draw'
                               if mode == '--gles31-point-sizes-draw' else
                               '--public-gles31-first-vertex-draw'
                               if mode == '--gles31-first-vertex-draw' else
                               '--public-gles31-line-strip-draw'
                               if mode == '--gles31-line-strip-draw' else
                               '--public-gles31-line-loop-draw'
                               if mode == '--gles31-line-loop-draw' else
                               '--public-gles31-triangle-strip-draw'
                               if mode == '--gles31-triangle-strip-draw' else
                               '--public-gles31-offset-attribute-draw'
                               if mode == '--gles31-offset-attribute-draw' else
                               '--public-gles31-triangle-fan-draw'
                               if mode == '--gles31-triangle-fan-draw' else
                               '--public-gles31-vertex-uniform-block-draw'
                               if mode == '--gles31-vertex-uniform-block-draw' else
                               '--public-' + mode[2:] if mode in GLES_RESOURCE_DRAWS else
                               '--public-gles31-full-resource-combo-draw'
                               if mode == '--gles31-full-resource-combo-draw' else
                               '--public-gles31-ubo-alias-limit-draw'
                               if mode == '--gles31-ubo-alias-limit-draw' else
                               '--public-gles31-uniform-block-draw'
                               if mode == '--gles31-uniform-block-draw' else
                               '--public-gles31-depth-equal-draw'
                               if mode == '--gles31-depth-equal-draw' else
                               '--public-gles31-depth-write-mask-draw'
                               if mode == '--gles31-depth-write-mask-draw' else
                               '--public-gles31-d24-depth-quantization-draw'
                               if mode == '--gles31-d24-depth-quantization-draw' else
                               '--public-gles31-color-mask-draw'
                               if mode == '--gles31-color-mask-draw' else
                               '--public-gles31-color-mask-zero-draw'
                               if mode == '--gles31-color-mask-zero-draw' else
                               '--public-gles31-blend-minmax-draw'
                               if mode == '--gles31-blend-minmax-draw' else
                               '--public-gles31-blend-dst-color-draw'
                               if mode == '--gles31-blend-dst-color-draw' else
                               '--public-gles31-blend-src-color-draw'
                               if mode == '--gles31-blend-src-color-draw' else
                               '--public-gles31-blend-inv-src-color-draw'
                               if mode == '--gles31-blend-inv-src-color-draw' else
                               '--public-gles31-blend-dst-alpha-draw'
                               if mode == '--gles31-blend-dst-alpha-draw' else
                               '--public-gles31-blend-inv-dst-alpha-draw'
                               if mode == '--gles31-blend-inv-dst-alpha-draw' else
                               '--public-gles31-blend-src-alpha-fract-draw'
                               if mode == '--gles31-blend-src-alpha-fract-draw' else
                               '--public-gles31-blend-alpha-subtract-draw'
                               if mode == '--gles31-blend-alpha-subtract-draw' else
                               '--public-gles31-blend-reverse-subtract-draw'
                               if mode == '--gles31-blend-reverse-subtract-draw' else
                               '--public-gles31-blend-reverse-alpha-draw'
                               if mode == '--gles31-blend-reverse-alpha-draw' else
                               '--public-gles31-blend-inv-dst-color-draw'
                               if mode == '--gles31-blend-inv-dst-color-draw' else
                               '--public-gles31-blend-src-alpha-saturate-draw'
                               if mode == '--gles31-blend-src-alpha-saturate-draw' else
                               '--public-gles31-blend-cull-draw'
                               if mode == '--gles31-blend-cull-draw' else
                               '--public-gles31-blend-depth-stencil-draw'
                               if mode == '--gles31-blend-depth-stencil-draw' else
                               '--public-gles31-blend-alpha-draw'
                               if mode == '--gles31-blend-alpha-draw' else
                               '--public-gles31-invalid-vertex-binding-draw'
                               if mode == '--gles31-invalid-vertex-binding-draw' else
                               '--public-gles31-invalid-attribute-binding-draw'
                               if mode == '--gles31-invalid-attribute-binding-draw' else
                               '--public-gles31-invalid-attribute-state-draw'
                               if mode == '--gles31-invalid-attribute-state-draw' else
                               '--public-gles31-additive-blend-draw'
                               if mode == '--gles31-additive-blend-draw' else
                               '--public-gles31-blend-separate-draw'
                               if mode == '--gles31-blend-separate-draw' else
                               '--public-gles31-blend-constant-draw'
                               if mode == '--gles31-blend-constant-draw' else
                               '--public-gles31-blend-color-clamp-draw'
                               if mode == '--gles31-blend-color-clamp-draw' else
                               '--public-gles31-blend-constant-alpha-draw'
                               if mode == '--gles31-blend-constant-alpha-draw' else
                               '--public-gles31-blend-inv-constant-color-draw'
                               if mode == '--gles31-blend-inv-constant-color-draw' else
                               '--public-gles31-blend-inv-constant-alpha-draw'
                               if mode == '--gles31-blend-inv-constant-alpha-draw' else
                               '--public-gles31-blend-mask-draw'
                               if mode == '--gles31-blend-mask-draw' else
                               '--public-gles31-blend-subtract-draw'
                               if mode == '--gles31-blend-subtract-draw' else
                               '--public-gles31-blend-depth-draw'
                               if mode == '--gles31-blend-depth-draw' else
                               '--public-gles31-blend-depth-scissor-draw'
                               if mode == '--gles31-blend-depth-scissor-draw' else
                               '--public-gles31-stencil-test-draw'
                               if mode == '--gles31-stencil-test-draw' else
                               '--public-gles31-stencil-always-draw'
                               if mode == '--gles31-stencil-always-draw' else
                               '--public-gles31-stencil-scissor-draw'
                               if mode == '--gles31-stencil-scissor-draw' else
                               '--public-gles31-stencil-lequal-draw'
                               if mode == '--gles31-stencil-lequal-draw' else
                               '--public-gles31-stencil-gequal-draw'
                               if mode == '--gles31-stencil-gequal-draw' else
                               '--public-gles31-stencil-greater-draw'
                               if mode == '--gles31-stencil-greater-draw' else
                               '--public-gles31-stencil-less-draw'
                               if mode == '--gles31-stencil-less-draw' else
                               '--public-gles31-stencil-notequal-draw'
                               if mode == '--gles31-stencil-notequal-draw' else
                               '--public-gles31-invalid-stencil-state-draw'
                               if mode == '--gles31-invalid-stencil-state-draw' else
                               '--public-gles31-stencil-two-sided-draw'
                               if mode == '--gles31-stencil-two-sided-draw' else
                               '--public-gles31-stencil-ops-wrap-draw'
                               if mode == '--gles31-stencil-ops-wrap-draw' else
                               '--public-gles31-blend-stencil-draw'
                               if mode == '--gles31-blend-stencil-draw' else
                               '--public-gles31-depth-stencil-combo-draw'
                               if mode == '--gles31-depth-stencil-combo-draw' else
                               '--public-gles31-depth-stencil-scissor-draw'
                               if mode == '--gles31-depth-stencil-scissor-draw' else
                               '--public-gles31-invalid-blend-state-draw'
                               if mode == '--gles31-invalid-blend-state-draw' else
                               '--public-gles31-four-attachments-draw'
                               if mode == '--gles31-four-attachments-draw' else
                               '--public-gles31-four-attachments-scissor-draw'
                               if mode == '--gles31-four-attachments-scissor-draw' else
                               '--public-gles31-four-attachments-blend-depth-draw'
                               if mode == '--gles31-four-attachments-blend-depth-draw' else
                               '--public-gles31-four-attachments-blend-depth-stencil-draw'
                               if mode == '--gles31-four-attachments-blend-depth-stencil-draw' else
                               '--public-gles31-four-attachments-blend-depth-scissor-draw'
                               if mode == '--gles31-four-attachments-blend-depth-scissor-draw' else
                               '--public-gles31-four-attachments-independent-blend-depth-stencil-draw'
                               if mode == '--gles31-four-attachments-independent-blend-depth-stencil-draw' else
                               '--public-gles31-four-attachments-independent-blend-draw'
                               if mode == '--gles31-four-attachments-independent-blend-draw' else
                               '--public-gles31-clip-draw'
                               if mode == '--gles31-clip-draw' else
                               '--public-gles31-viewport-scissor-clip-draw'
                               if mode == '--gles31-viewport-scissor-clip-draw' else
                               '--public-gles31-invalid-viewport-scissor-draw'
                               if mode == '--gles31-invalid-viewport-scissor-draw' else
                               '--public-gles31-clip-state-combo-draw'
                               if mode == '--gles31-clip-state-combo-draw' else
                               '--public-gles31-line-clip-draw'
                               if mode == '--gles31-line-clip-draw' else
                               '--public-gles31-clip-boundary-draw'
                               if mode == '--gles31-clip-boundary-draw' else
                               '--public-gles31-line-clip-varying-draw'
                               if mode == '--gles31-line-clip-varying-draw' else
                               '--public-gles31-invalid-clip-state-draw'
                               if mode == '--gles31-invalid-clip-state-draw' else
                               '--public-gles31-side-clip-draw'
                               if mode == '--gles31-side-clip-draw' else
                               '--public-gles31-point-clip-draw'
                               if mode == '--gles31-point-clip-draw' else
                               '--public-gles31-perspective-clip-draw'
                               if mode == '--gles31-perspective-clip-draw' else
                               '--public-gles31-perspective-extreme-varying-draw'
                               if mode == '--gles31-perspective-extreme-varying-draw' else
                               '--public-gles31-perspective-extreme-clip-draw'
                               if mode == '--gles31-perspective-extreme-clip-draw' else
                               '--public-gles31-clip-varying-draw'
                               if mode == '--gles31-clip-varying-draw' else
                               '--public-gles31-scissor-clear-draw'
                               if mode == '--gles31-scissor-clear-draw' else
                               '--public-gles31-scissor-clear-empty-draw'
                               if mode == '--gles31-scissor-clear-empty-draw' else
                               '--public-gles31-scissor-outside-clear-draw'
                               if mode == '--gles31-scissor-outside-clear-draw' else
                               '--public-gles31-cull-front-draw'
                               if mode == '--gles31-cull-front-draw' else
                               '--public-gles31-cull-front-cw-draw'
                               if mode == '--gles31-cull-front-cw-draw' else
                               '--public-gles31-invalid-cull-state-draw'
                               if mode == '--gles31-invalid-cull-state-draw' else
                               '--public-gles31-flat-varying-draw'
                               if mode == '--gles31-flat-varying-draw' else
                               '--public-gles31-flat-multi-draw'
                               if mode == '--gles31-flat-multi-draw' else
                               '--public-gles31-flat-clip-draw'
                               if mode == '--gles31-flat-clip-draw' else
                               '--public-gles31-cull-back-draw'
                               if mode == '--gles31-cull-back-draw' else
                               '--public-gles31-cull-front-back-draw'
                               if mode == '--gles31-cull-front-back-draw' else
                               '--public-gles31-depth-lequal-draw'
                               if mode == '--gles31-depth-lequal-draw' else
                               '--public-gles31-depth-gequal-draw'
                               if mode == '--gles31-depth-gequal-draw' else
                               '--public-gles31-depth-notequal-draw'
                               if mode == '--gles31-depth-notequal-draw' else
                               '--public-gles31-depth-never-draw'
                               if mode == '--gles31-depth-never-draw' else
                               '--public-gles31-depth-always-draw'
                               if mode == '--gles31-depth-always-draw' else
                               '--public-gles31-depth-greater-draw'
                               if mode == '--gles31-depth-greater-draw' else
                               '--public-gles31-invalid-depth-state-draw'
                               if mode == '--gles31-invalid-depth-state-draw' else
                               '--public-gles31-s8-pure-draw'
                               if mode == '--gles31-s8-pure-draw' else
                               '--public-gles31-u8-pure-draw'
                               if mode == '--gles31-u8-pure-draw' else
                               '--public-gles31-s16-pure-draw'
                               if mode == '--gles31-s16-pure-draw' else
                               '--public-gles31-u16-pure-draw'
                               if mode == '--gles31-u16-pure-draw' else
                               '--public-gles31-u32-pure-draw'
                               if mode == '--gles31-u32-pure-draw' else
                               '--public-gles31-s32-pure-draw'
                               if mode == '--gles31-s32-pure-draw' else
                               '--public-gles31-frontfacing-draw'
                               if mode == '--gles31-frontfacing-draw' else
                               '--public-gles31-lowp-draw'
                               if mode == '--gles31-lowp-draw' else
                               '--public-gles31-index-offset-draw'
                               if mode == '--gles31-index-offset-draw' else
                               '--public-gles31-uint-index-offset-draw'
                               if mode == '--gles31-uint-index-offset-draw' else
                               '--public-gles31-indexed-strip-offset-draw'
                               if mode == '--gles31-indexed-strip-offset-draw' else
                               '--public-gles31-pointcoord-draw'
                               if mode == '--gles31-pointcoord-draw' else
                               '--public-gles31-discard-draw'
                               if mode == '--gles31-discard-draw' else
                               '--public-gles31-fragcoord-draw'
                               if mode == '--gles31-fragcoord-draw' else
                               '--public-gles31-edge-tie-draw'
                               if mode == '--gles31-edge-tie-draw' else
                               '--public-gles31-mediump-draw'
                               if mode == '--gles31-mediump-draw' else
                               '--public-gles31-fixed16-draw'
                               if mode == '--gles31-fixed16-draw' else
                               '--public-gles31-uint2101010-draw'
                               if mode == '--gles31-uint2101010-draw' else
                               '--public-gles31-unorm2101010-draw'
                               if mode == '--gles31-unorm2101010-draw' else
                               '--public-gles31-snorm32-draw'
                               if mode == '--gles31-snorm32-draw' else
                               '--public-gles31-unorm32-draw'
                               if mode == '--gles31-unorm32-draw' else
                               '--public-gles31-s32-raw-draw'
                               if mode == '--gles31-s32-raw-draw' else
                               '--public-gles31-u32-raw-draw'
                               if mode == '--gles31-u32-raw-draw' else
                               '--public-gles31-u16-raw-draw'
                               if mode == '--gles31-u16-raw-draw' else
                               '--public-gles31-s16-raw-draw'
                               if mode == '--gles31-s16-raw-draw' else
                               '--public-gles31-snorm16-draw'
                               if mode == '--gles31-snorm16-draw' else
                               '--public-gles31-unorm16-draw'
                               if mode == '--gles31-unorm16-draw' else
                               '--public-gles31-u8-raw-draw'
                               if mode == '--gles31-u8-raw-draw' else
                               '--public-gles31-s8-raw-draw'
                               if mode == '--gles31-s8-raw-draw' else
                               '--public-gles31-f16-draw'
                               if mode == '--gles31-f16-draw' else
                               '--public-gles31-s8-normalized-draw'
                               if mode == '--gles31-s8-normalized-draw' else
                               '--public-gles31-divisor2-draw'
                               if mode == '--gles31-divisor2-draw' else
                               '--public-gles31-normalized-attribute-draw'
                               if mode == '--gles31-normalized-attribute-draw' else
                               '--public-gles31-offset-normalized-draw'
                               if mode == '--gles31-offset-normalized-draw' else
                               '--public-gles31-normalized-divisor-draw'
                               if mode == '--gles31-normalized-divisor-draw' else
                               '--public-gles31-mixed-attributes-divisor-draw'
                               if mode == '--gles31-mixed-attributes-divisor-draw' else
                               '--public-gles31-offset-normalized-divisor-draw'
                               if mode == '--gles31-offset-normalized-divisor-draw' else
                               '--public-gles31-ubyte-index-draw'
                               if mode == '--gles31-ubyte-index-draw' else
                               '--public-gles31-invalid-index-draw'
                               if mode == '--gles31-invalid-index-draw' else
                               '--public-gles31-invalid-instanced-draw'
                               if mode == '--gles31-invalid-instanced-draw' else
                               '--public-gles31-uint-index-draw'
                               if mode == '--gles31-uint-index-draw' else
                               '--public-gles31-vec2-attribute-draw'
                               if mode == '--gles31-vec2-attribute-draw' else
                               '--public-gles31-vec3-attribute-draw'
                               if mode == '--gles31-vec3-attribute-draw' else
                               '--public-gles31-depth-range-draw'
                               if mode == '--gles31-depth-range-draw' else
                               '--public-gles31-depth-range-reversed-draw'
                               if mode == '--gles31-depth-range-reversed-draw' else
                               '--public-gles31-depth-range-clamp-draw'
                               if mode == '--gles31-depth-range-clamp-draw' else
                               '--public-gles31-divisor-draw'
                               if mode == '--gles31-divisor-draw' else
                               '--public-gles31-instanced-draw'
                               if mode == '--gles31-instanced-draw' else
                               '--public-gles31-first-vertex-instanced-draw'
                               if mode == '--gles31-first-vertex-instanced-draw' else
                               '--public-gles31-indexed-instanced-draw'
                               if mode == '--gles31-indexed-instanced-draw' else
                               '--public-gles31-combined-input-draw'
                               if mode == '--gles31-combined-input-draw' else
                               '--public-gles31-restart-draw'
                               if mode == '--gles31-restart-draw' else
                               '--public-gles31-ubyte-restart-draw'
                               if mode == '--gles31-ubyte-restart-draw' else
                               '--public-gles31-ubyte-restart-offset-draw'
                               if mode == '--gles31-ubyte-restart-offset-draw' else
                               '--public-gles31-instanced-restart-draw'
                               if mode == '--gles31-instanced-restart-draw' else
                               '--public-gles31-uint-restart-draw'
                               if mode == '--gles31-uint-restart-draw' else
                               '--public-gles31-uint-restart-offset-draw'
                               if mode == '--gles31-uint-restart-offset-draw' else
                               '--public-gles31-base-vertex-draw'
                               if mode == '--gles31-base-vertex-draw' else
                               '--public-gles31-facing-cull-draw'
                               if mode == '--gles31-facing-cull-draw' else
                               '--public-gles31-polygon-offset-draw'
                               if mode == '--gles31-polygon-offset-draw' else
                               '--public-gles31-polygon-offset-equal-draw'
                               if mode == '--gles31-polygon-offset-equal-draw' else
                               '--public-gles31-polygon-offset-subunit-draw'
                               if mode == '--gles31-polygon-offset-subunit-draw' else
                               '--public-gles31-polygon-offset-factor-draw'
                               if mode == '--gles31-polygon-offset-factor-draw' else
                               '--public-gles31-d32f-polygon-offset-draw'
                               if mode == '--gles31-d32f-polygon-offset-draw' else
                               '--public-gles31-polygon-offset-point-bypass-draw'
                               if mode == '--gles31-polygon-offset-point-bypass-draw' else
                               '--public-gles31-polygon-offset-line-bypass-draw'
                               if mode == '--gles31-polygon-offset-line-bypass-draw' else
                               '--public-gles31-polygon-offset-no-depth-bypass-draw'
                               if mode == '--gles31-polygon-offset-no-depth-bypass-draw' else
                               '--public-gles31-polygon-offset-frag-depth-bypass-draw'
                               if mode == '--gles31-polygon-offset-frag-depth-bypass-draw' else
                               '--public-gles31-polygon-offset-units-draw'
                               if mode == '--gles31-polygon-offset-units-draw' else
                               '--public-gles31-polygon-offset-stencil-only-bypass-draw'
                               if mode == '--gles31-polygon-offset-stencil-only-bypass-draw' else
                               '--public-gles31-polygon-offset-positive-draw'
                               if mode == '--gles31-polygon-offset-positive-draw' else
                               '--public-gles31-polygon-offset-slope-draw'
                               if mode == '--gles31-polygon-offset-slope-draw' else
                               '--public-gles31-wide-line-draw'
                               if mode == '--gles31-wide-line-draw' else
                               '--public-gles31-invalid-line-width-draw'
                               if mode == '--gles31-invalid-line-width-draw' else
                               '--public-gles31-wide-line-max-draw'
                               if mode == '--gles31-wide-line-max-draw' else
                               '--public-gles31-line-draw'
                               if mode == '--gles31-line-draw' else
                               '--public-gles31-line-endpoint-precision-draw'
                               if mode == '--gles31-line-endpoint-precision-draw' else
                               '--public-gles31-viewport-draw'
                               if mode == '--gles31-viewport-draw' else
                               '--public-gles31-viewport-negative-draw'
                               if mode == '--gles31-viewport-negative-draw' else
                               '--public-gles31-viewport-boundary-draw'
                               if mode == '--gles31-viewport-boundary-draw' else
                               '--public-gles31-viewport-min-origin-draw'
                               if mode == '--gles31-viewport-min-origin-draw' else
                               '--public-gles31-viewport-clamp-draw'
                               if mode == '--gles31-viewport-clamp-draw' else
                               '--public-gles31-scissor-draw'
                               if mode == '--gles31-scissor-draw' else
                               '--public-gles31-scissor-clamp-draw'
                               if mode == '--gles31-scissor-clamp-draw' else
                               '--public-gles31-scissor-empty-draw'
                               if mode == '--gles31-scissor-empty-draw' else
                               '--public-gles31-scissor-outside-draw'
                               if mode == '--gles31-scissor-outside-draw' else
                               '--public-gles31-scissor-negative-origin-draw'
                               if mode == '--gles31-scissor-negative-origin-draw' else
                               '--public-gles31-combined-textures')
            controller = [controller_mode]
            if hold_patch_fetch:
                controller.extend(['--hold-patch-fetch', hold_patch_fetch])
            if mode in GLES_RENDERED_DEPTH:
                controller = ['--public-gl-depth-texture', '--gles-depth-texture', '--default-shadow-capability',
                              '--depth-texture-target', '2d', '--depth-texture-bits', str(bits),
                              '--shadow-compare', comparison]
            sample_replay([*controller, '--executor',
                           str(build / 'model/native_product_driver'), '--executor-qualification',
                           str(build / 'executor.json'), '--joint-verilator-rtl', str(dut / 'rtl'),
                           '--bridge-command', str(bridge), '--bridge-container-name', name, '--timeout', str(timeout)])
        elif compute:
            executor, observed = compute
            case = 'public-' + mode.removeprefix('--').replace('-textures', '')
            argv = container + executable + profiles + [f'/replay/{case}']
            replay_case(gpu, source, directory, image, timeout, case, None, None, executor,
                        identities, prepare=False, public_bridge=(argv, name, observed, mode))
        else:
            if mode == '--gles32-diagnostics':
                # Isolate Mesa's process-wide dispatch state while keeping
                # the producer binary and the discovered device fixed.
                for option in ('--debug-object-preflight', '--visibility-preflight', '--reset-status-preflight'):
                    subprocess.run(container + [executable[0], option, profiles[0]], check=True, timeout=timeout)
                for option in ('--gles32-resource-bounds', '--gles32-robust-api'):
                    subprocess.run(container + [executable[0], option, *profiles], check=True, timeout=timeout)
                check_inputs(identities)
                return
            if mode == '--gles32-robust-api':
                subprocess.run(container + [executable[0], '--reset-status-preflight', profiles[0]],
                               check=True, timeout=timeout)
            if mode == '--visibility-preflight':
                subprocess.run(container + executable + profiles[:1], check=True, timeout=timeout)
            elif mode == '--gles31-uploads':
                failed = []
                for group in UPLOAD_GROUPS:
                    result = subprocess.run(container + [executable[0], f'{mode}-{group}'] + profiles, timeout=timeout)
                    if result.returncode:
                        failed.append(group)
                require(not failed, f'failed texture upload preflights {failed}')
            else:
                subprocess.run(container + executable + profiles, check=True, timeout=timeout)
        check_inputs(identities)
    finally:
        remove_container(name)


def replay_rendered(gpu, source, directory, image, timeout, executor, identities, sample_profile,
                    compute_profile, samples_list):
    name = f'gpu-{directory.name}-build'
    compile_argv = producer_container(gpu, source, directory, image, name, timeout)
    try:
        subprocess.run(compile_argv + ['python3', '-B', '/source/scripts/test_native_five.py',
            '--joint-geometry-producer', '--rendered-attachment-compute', '--sanitize', '--build', '/replay/build'],
            check=True, timeout=timeout)
    finally:
        remove_container(name)
    producer_binary = directory / 'build/native-five-geometry'
    receipt = strict_json(regular(directory / 'build/producer-build.json'))
    require(receipt['sanitize'] is True and receipt['executable_sha256'] == digest(regular(producer_binary)),
            'rendered attachment producer identity differs from the sanitized Mesa build')
    sources = source / 'userspace/tests/native_sample_essl'
    for path in (producer_binary, directory / 'build/libopengpu-compute-fixture.so',
                 directory / 'build/producer-build.json', *sorted(sources.iterdir())):
        if path.is_file():
            identities[path] = digest(regular(path))
    qualification = partial(check_inputs, identities)

    def replay_one(samples):
        qualification()
        case = f'msaa-{samples}'
        session = directory / case
        for phase in ('graphics', 'compute'):
            (session / phase).mkdir(parents=True)
        name = f'gpu-{directory.name}-{samples}'
        command = producer_container(gpu, source, directory, image, name, timeout) + [
            '/replay/build/native-five-geometry', '--rendered-attachment-compute-live',
            '/source/userspace/tests/native_sample_essl', '/replay/graphics-profile.bin',
            '/replay/attachment-profile.bin', f'/replay/{case}', str(samples)]
        bridge = None
        try:
            with (session / 'bridge.log').open('x') as bridge_log, (session / 'execution.log').open('x') as execution_log:
                bridge = subprocess.Popen(command, stdout=bridge_log, stderr=subprocess.STDOUT, start_new_session=True)
                draw, dispatch = run_attachment(bridge, executor, session, timeout, samples, sample_profile,
                                                compute_profile, execution_log, qualification)
            print(f'{samples}x original attachment passed draw and compute on one DUT in '
                  f'{draw} and {dispatch} service cycles, including guards and both cleanups.', flush=True)
        except BaseException:
            if bridge is not None and bridge.poll() is None:
                for phase in ('graphics', 'compute'):
                    atomic(session / phase / 'error', b'rendered attachment qualification failed\n')
            for path in (session / 'bridge.log', session / 'execution.log'):
                if path.exists():
                    print(path.read_text(errors='replace')[-5000:], end='', file=sys.stderr)
            raise
        finally:
            try:
                stop_group(bridge)
            finally:
                if bridge is not None:
                    remove_container(name)
        shutil.rmtree(session)

    with ThreadPoolExecutor(max_workers=len(samples_list)) as pool:
        list(pool.map(replay_one, samples_list))


def replay_indirect(gpu, source, directory, image, timeout, executor, identities, sample_profile,
                    compute_profile, layouts, *, public_gl=False):
    builder = f'gpu-{directory.name}-build'
    try:
        subprocess.run(producer_container(gpu, source, directory, image, builder, timeout) + [
            'python3', '-B', '/source/scripts/test_native_five.py', '--public-gl-vertex-producer',
            '--gpu-indirect-draw-compute', '--sanitize', '--build', '/replay/build'], check=True, timeout=timeout)
    finally:
        remove_container(builder)
    shader = 'userspace/tests/native_sample_essl/indirect-draw-args.comp'
    for path in (source / shader, *(directory / 'build' / name for name in (
            'native-gl-vertex', 'libopengpu-compute-compiler.so', 'libopengpu-compute-fixture.so'))):
        identities[path] = digest(regular(path))
    qualification = partial(check_inputs, identities)

    def replay_one(layout):
        qualification()
        session = directory / layout
        for phase in ('compute', 'graphics'):
            (session / phase).mkdir(parents=True)
        name = f'gpu-{directory.name}-{layout}'
        mode = 'gpu-public-indirect' if public_gl else 'gpu-indirect'
        command = producer_container(gpu, source, directory, image, name, timeout) + [
            '/replay/build/native-gl-vertex', f'--{mode}-{layout}-live', '/replay/graphics-profile.bin',
            '/replay/profile.bin', '/source/' + shader, f'/replay/{layout}/compute', f'/replay/{layout}/graphics']
        bridge = None
        try:
            with (session / 'bridge.log').open('x') as bridge_log, (session / 'execution.log').open('x') as execution_log:
                bridge = subprocess.Popen(command, stdout=bridge_log, stderr=subprocess.STDOUT, start_new_session=True)
                dispatch, draw = run_indirect_draw(bridge, executor, session, timeout, layout, sample_profile,
                                                   compute_profile, execution_log, qualification)
            print(f'{layout}: original indirect argument compute and draw passed in {dispatch} and {draw} '
                  'service cycles, including publication and both cleanups.', flush=True)
        except BaseException:
            for path in (session / 'bridge.log', session / 'execution.log'):
                if path.exists():
                    print(path.read_text(errors='replace')[-5000:], end='', file=sys.stderr)
            raise
        finally:
            try:
                stop_group(bridge)
            finally:
                if bridge is not None:
                    remove_container(name)
        shutil.rmtree(session)

    with ThreadPoolExecutor(max_workers=len(layouts)) as pool:
        list(pool.map(replay_one, layouts))


def finish_compute_recovery(session, bridge, running, timeout, observed, identities, *, fetch, history, walk, indirect):
    from contextlib import ExitStack
    from compute_image_source import source_read_fault_proof
    from compute_checked_gather_source import compute_recovery_identity, public_fetch_fault_plan, public_walk_fault_plan
    from compute_indirect_oracle import capture, retained_extents, RetainedMemory, equal_bytes, count_fault_plan
    import compute_indirect_protocol as protocol
    import compute_indirect_phase_protocol as phase
    from compute_owner_controller import unchanged_inputs
    from compute_owner_protocol import (held_bytes, failed_held_bytes, retired_bytes, failed_retired_bytes,
                                        checked_cleanup, cleanup_authorization)

    results = session / 'results'
    frozen = []
    opcode = 14 if indirect else 0
    with ExitStack() as stack:
        for index in range(2):
            local = session / 'retry' if index else session
            destination = results / 'retry' if index else results
            wait_file(local / 'READY', bridge, running, timeout)
            inputs = {name: input_digest(local / name) for name in
                      ('union.memory', 'record-0.capture', 'oracle.json', 'gather-input.json', 'originals.bytes')}
            frozen.append((local, inputs))
            upload = stack.enter_context(SparseMemory(local / 'union.memory'))
            baseline = RetainedMemory(cleaned, upload, retained) if index else upload
            recipe = strict_json(local / 'oracle.json')
            recipe.update(imageAtomics=not indirect, gather=strict_json(local / 'gather-input.json'))
            packet = (local / 'record-0.capture').read_bytes()
            if indirect:
                require(recipe['gather']['bounded'] == 1 and not recipe['gather']['counterPhysical'],
                        'expected bounded indirect recovery bindings')
            command = public_gles31_ready(baseline, recipe, packet, observed, indirect=indirect)
            _, counts, _, inactive, actions, registers = capture(packet, opcode, observed)
            originals = Originals((local / 'originals.bytes').read_bytes())
            originals.verify(baseline, index, opcode, command)
            current = compute_recovery_identity(baseline, recipe, originals, counts if indirect else None)
            if not index:
                identity = current
                retained = retained_extents(upload, originals, inactive, actions)
                if indirect:
                    plan = count_fault_plan(counts)
                elif walk:
                    plan = public_walk_fault_plan(upload, recipe, originals, registers, walk)
                elif fetch:
                    plan = public_fetch_fault_plan(recipe, originals)
                else:
                    plan = public_image_fault_plan(upload, recipe)
                atomic(local / 'record-0.fault-plan', plan)
                inputs['record-0.fault-plan'] = input_digest(local / 'record-0.fault-plan')
            else:
                require(identity == current, 'retry changed original bindings or shader')
            atomic(local / 'context', struct.pack('<I', recipe['context']))
            inputs['context'] = input_digest(local / 'context')
            atomic(local / 'BEGIN_EXECUTION', phase.execution(index))
            wait_file(local / 'record-0.held.json', bridge, running, timeout)
            held = strict_json(local / 'record-0.held.json')
            require(held['commandId'] == command, 'wrong recovery completion')
            if indirect:
                if not index:
                    faults = held['physicalReadFaults']
                require(held['resultStatus'] == (0 if index else 13) and faults > 0 and
                        held['physicalReadFaults'] == held['injectedReadFaults'] == faults and
                        not held['physicalWriteFaults'] and (index or not held['writeBusBytes']),
                        'wrong indirect recovery fault or traffic')
                response = protocol.held_bytes(held)
            else:
                if not index:
                    source_read_fault_proof(held)
                response = (held_bytes if index else failed_held_bytes)(held)
            atomic(local / 'record-0.held.response', response)
            wait_file(local / 'record-0.retired.json', bridge, running, timeout)
            result = strict_json(local / 'record-0.retired.json')
            if indirect:
                response = protocol.retired_bytes(result, held)
                require(all(result[k] == held[k] for k in ('physicalReadFaults', 'injectedReadFaults',
                        'physicalWriteFaults', 'writeBusBytes')), 'indirect traffic changed at retirement')
            else:
                response = (retired_bytes if index else failed_retired_bytes)(result, held)
                if not index:
                    source_read_fault_proof(result, held)
            after = stack.enter_context(SparseMemory(destination / 'record-0.memory'))
            if index:
                verify_public_gles31(baseline, after, recipe)
            else:
                equal_bytes(baseline, after)
            data = (destination / 'record-0.originals').read_bytes()
            originals.verify_returned(data, after)
            for path, digests in frozen:
                unchanged_inputs(path, digests)
            atomic(local / 'returned.bytes', data)
            atomic(local / 'record-0.retired.response', response)
            if index:
                wait_file(local / 'cleanup_wait', bridge, running, timeout)
            atomic(local / 'BEGIN_CLEANUP', cleanup_authorization() if index else phase.cleanup_authorization(0))
            wait_file(local / 'cleanup.json', bridge, running, timeout)
            cleanup = strict_json(local / 'cleanup.json')
            if history:
                from compute_checked_gather_source import verify_fault_history
                cycles = verify_fault_history(local, held)
                if not index:
                    print(f"GDF1 acceptance cycle {cycles}, Linux diagnostic POP verified.", flush=True)
            if not index:
                ack = phase.phase_response(cleanup, command=command, context=recipe['context'], index=0)
                require(cleanup['publications'] == (1 if indirect else 3), 'wrong recovery publication count')
                cleaned = stack.enter_context(SparseMemory(destination / 'cleanup.memory'))
                originals.verify(cleaned, 0, opcode, command)
                atomic(local / 'PHASE_RESPONSE', ack)
            else:
                checked_cleanup(cleanup)
                require(running.wait(timeout=timeout) == 0 and bridge.poll() is None, 'failed recovery cleanup')
                check_inputs(identities)
                for path, digests in frozen:
                    unchanged_inputs(path, digests)
                atomic(local / 'FINAL_RESPONSE', b'OGCMOK01\x01\x00\x00\x00')
                require(bridge.wait(timeout=timeout) == 0, 'source rejected recovered job')
            print(f"Compute recovery phase {index} passed in {result['serviceCycles']} service cycles.", flush=True)


def replay_case(gpu, source, directory, image, timeout, case, profile_wire, wire, executor, identities, *, prepare,
                public_bridge=None):
    session = directory / case
    session.mkdir()
    if public_bridge:
        argv, name, observed, mode = public_bridge
    else:
        name = f'gpu-{directory.name}'
        argv = producer(gpu, source, directory, image, name, timeout, case, profile_wire, prepare)
    bridge = running = None
    try:
        with (session / 'bridge.log').open('x') as bridge_log, (session / 'execution.log').open('x') as execution_log:
            bridge = subprocess.Popen(argv, stdout=bridge_log, stderr=subprocess.STDOUT, start_new_session=True)
            wait_file(session / 'READY', bridge, None, timeout)
            if public_bridge and mode.endswith((*IMAGE_RECOVERY_MODES, INDIRECT_RECOVERY)):
                (session / 'retry').mkdir()
                walk = next((level for suffix, level in WALK_RECOVERY.items() if mode.endswith(suffix)), None)
                indirect = mode.endswith(INDIRECT_RECOVERY)
                history = indirect or bool(walk) or mode.endswith(GDF_RECOVERY_MODES)
                replay = ('--active-gles-indirect-recovery' if indirect else
                          '--active-gles-image-gdf-recovery' if history else '--active-gles-image-recovery')
                running = subprocess.Popen([executor, replay, session / 'results', session],
                    env=dict(os.environ, OPENGPU_COMPUTE_HOST_TIMEOUT=str(timeout)),
                    stdout=execution_log, stderr=subprocess.STDOUT, start_new_session=True)
                finish_compute_recovery(session, bridge, running, timeout, observed, identities,
                                      fetch=mode.endswith('-image-fetch-recovery'), history=history, walk=walk, indirect=indirect)
                return
            if prepare:
                build = directory / 'build'
                if case in NORMALIZED_PACKING_FORMATS:
                    shaders = [item + '.comp' for item in NORMALIZED_PACKING_FORMATS]
                elif case in BITFIELD_CASES:
                    shaders = [item + '.comp' for item in BITFIELD_CASES]
                elif case in PLAIN_COMPUTE_SCHEMAS:
                    shaders = [case + '.comp']
                else:
                    shaders = sorted({checked_gather_shader(item) for item in CHECKED_GATHER_CASES})
                for path in (build / 'compute_host_frontend', *(build / 'glsl' / shader for shader in shaders)):
                    identities[path] = digest(regular(path))
            check_inputs(identities)
            inputs = {file: input_digest(session / file) for file in ('union.memory', 'record-0.capture', 'oracle.json')}
            description = strict_json(session / 'oracle.json')
            verify_outputs = verify_compute
            indirect_fault = False
            indirect_command = None
            watchdog_command = public_fault_command = None
            execution = [executor, '--active-owner', session / 'union.memory']
            if public_bridge:
                inputs['gather-input.json'] = input_digest(session / 'gather-input.json')
                description['gather'] = strict_json(session / 'gather-input.json')
                suffix = mode.removeprefix('--gles31-compute-textures').removeprefix('--gles32-compute-textures')
                description['shortStorage'] = suffix == '-bounded-storage'
                entry_target = ENTRY_WATCHDOGS.get(suffix)
                description['imageAtomics'] = suffix in PUBLIC_IMAGE_MODES
                description['imageGroup'] = IMAGE_GROUPS.get(suffix)
                description['sharedGroup'] = suffix.startswith('-image-group-shared')
                description['imageBounds'] = suffix.startswith('-image-bounds')
                image_mode = suffix.removesuffix('-plane')
                selected_plane = 5 if image_mode == '-image-bounds-cube-mip' else 1
                description['imagePlane'] = selected_plane if suffix.endswith('-mip-plane') else 0
                description['imageMip'] = 2 if image_mode == '-image-bounds-y-mip2' else int(
                    image_mode.endswith('-mip') and description['imageBounds'])
                description['imageTarget'] = {
                    '-image-bounds-array': 1, '-image-bounds-cube': 2, '-image-bounds-3d': 3,
                }.get(image_mode.removesuffix('-mip'), 0)
                description['imageBoundsY'] = suffix in ('-image-bounds-y', '-image-bounds-y-mip2')
                description['imageContention'] = suffix == '-image-contention'
                indirect = suffix in INDIRECT_COMPUTE_SUFFIXES
                if indirect:
                    execution[1] = '--active-short-indirect'
                require(suffix in PUBLIC_COMPUTE_MODES and
                    bool(description['gather'].get('counterPhysical')) == (suffix == '-bounded-counter') and
                    description['gather'].get('bounded') == int(indirect or suffix == '-bounded' or description['imageBounds'] or description['shortStorage']) and all(
                    description['gather'].get(key) == int(suffix == option)
                    for key, option in (('signed', '-i'), ('float', '-f'), ('border', '-border'),
                                        ('msaa', '-msaa'), ('offset', '-offset'))),
                    'compute inputs disagree with the requested GLES case')
                flow = suffix == '-flow'
                with SparseMemory(session / 'union.memory') as initial:
                    packet = (session / 'record-0.capture').read_bytes()
                    command = public_gles31_ready(initial, description, packet, observed, flow=flow, indirect=indirect)
                    if suffix in ('-image-watchdog', *ENTRY_WATCHDOGS, '-image-write-watchdog'):
                        channel = 'write' if suffix == '-image-write-watchdog' else 'read'
                        watchdog_command = command
                        if entry_target:
                            from compute_checked_gather_source import entry_watchdog_plan
                            target_plan = entry_watchdog_plan(initial, description, packet, observed, entry_target)
                        else:
                            target_plan = public_image_fault_plan(initial, description)
                        _, first, end = struct.unpack('<8sQQ', target_plan)
                        plan = session / 'record-0.reset.plan'
                        atomic(plan, struct.pack('<8sIQQ', b'OGCRP001', 2 if channel == 'write' else 1, first, end))
                        inputs[plan.name] = input_digest(plan)
                        execution[1] = '--active-gles-image-watchdog' if entry_target else '--active-gles' + suffix
                    if suffix == '-image-read-fault':
                        public_fault_command = command
                        plan = session / 'record-0.fault-plan'
                        atomic(plan, public_image_fault_plan(initial, description))
                        inputs[plan.name] = input_digest(plan)
                        execution[1] = '--active-gles-image-read-fault'
                    if indirect:
                        indirect_command = command
                        indirect_fault = suffix == INDIRECT_FAULT
                        if indirect_fault:
                            from compute_indirect_oracle import capture, count_fault_plan
                            _, args, *_ = capture((session / 'record-0.capture').read_bytes(), 14, observed)
                            plan = session / 'record-0.fault-plan'
                            atomic(plan, count_fault_plan(args))
                            inputs[plan.name] = input_digest(plan)
                            execution[1] = '--active-short-indirect-fault'
                    if flow:
                        inputs['originals.bytes'] = input_digest(session / 'originals.bytes')
                        originals = Originals((session / 'originals.bytes').read_bytes())
                        originals.verify(initial, 0, 0, command)
                        require(any(o.physical == description['outputPhysical'] for o in originals.objects.values()),
                                'missing original SSBO for publication')
                        execution = [executor, '--active-ssbo-publication']

                def verify_outputs(before, after, oracle):
                    verify_public_gles31(before, after, oracle, flow=flow)
                    if flow:
                        data = (session / 'results/record-0.originals').read_bytes()
                        originals.verify_returned(data, after)
                        atomic(session / 'returned.bytes', data)
            elif case in PLAIN_COMPUTE_SCHEMAS:
                require(description.get('schema') == PLAIN_COMPUTE_SCHEMAS[case],
                        'producer supplied a different compute result schema')
                if case in NORMALIZED_PACKING_FORMATS or case in BITFIELD_CASES:
                    require(description.get('sourceCase') == case, 'producer supplied a different source case')
            else:
                require(description.get('sourceCase') == case, 'producer supplied a different gather case')
                with SparseMemory(session / 'union.memory') as initial:
                    ready(initial, description, (session / 'record-0.capture').read_bytes(), wire)
                verify_outputs = verify
            results = session / 'results'
            env = dict(os.environ, OPENGPU_COMPUTE_HOST_TIMEOUT=str(timeout))
            running = subprocess.Popen([*execution, results, session],
                                       env=env, stdout=execution_log, stderr=subprocess.STDOUT, start_new_session=True)
            if watchdog_command is not None:
                from compute_image_reset import reset_receipt_bytes
                from compute_checked_gather_source import verify_watchdog_memory
                returned = None
                for phase in ('held', 'busy', 'ack', 'retired'):
                    path = session / f'record-0.reset.{phase}.json'
                    wait_file(path, bridge, running, timeout)
                    observed_reset = strict_json(path)
                    response = reset_receipt_bytes(observed_reset, phase, channel, returned, watchdog=True)
                    require(observed_reset['commandId'] == watchdog_command, 'wrong watchdog owner')
                    if phase == 'ack':
                        with SparseMemory(session / 'union.memory') as before, SparseMemory(results / 'record-0.memory') as after:
                            if entry_target:
                                from compute_owner_oracle import verify_byte_changes
                                verify_byte_changes(before, after, [])
                            else:
                                verify_watchdog_memory(before, after, description)
                    atomic(path.with_suffix('.response'), response)
                    returned = observed_reset
                wait_file(session / 'cleanup_wait', bridge, running, timeout)
                finish_owner_cleanup(session, bridge, running, timeout, inputs, partial(check_inputs, identities), returned)
            else:
                returned = finish_compute_session(
                    session, bridge, running, timeout, description, inputs, partial(check_inputs, identities),
                    public_fault_command=public_fault_command, verify_outputs=verify_outputs,
                    indirect_command=indirect_command, indirect_fault=indirect_fault)
        checks = (f'entry {entry_target} watchdog, unchanged memory, guilty reset and lost context'
                  if watchdog_command is not None and entry_target
                  else f'{channel} watchdog, two accepted increments, guilty reset and lost context' if watchdog_command is not None
                  else 'physical image read failure, unchanged memory, EIO callback' if public_fault_command is not None
                  else 'indirect count read failure, unchanged memory, GDF1 callback' if indirect_fault
                  else 'original output, guards')
        print(f"{case} passed {checks}, retirement and cleanup in "
              f"{returned['serviceCycles']} service cycles.", flush=True)
    except BaseException:
        if bridge is not None and bridge.poll() is None:
            try:
                atomic(session / 'error', b'checked gather controller failed; cleanup not authorized\n')
            except (OSError, ValueError):
                pass
        for path in (session / 'bridge.log', session / 'execution.log'):
            if path.exists():
                print(path.read_text(errors='replace')[-5000:], end='', file=sys.stderr)
        raise
    finally:
        try:
            stop_group(running)
        finally:
            try:
                stop_group(bridge)
            finally:
                if bridge is not None:
                    remove_container(name)
    shutil.rmtree(session)


def main():
    from native_sample_owner_oracle import GALLIUM_RESOLVE_CASES, TYPED_MRT_GROUPS

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--dut', type=Path, required=True, help='shared GSS6/GJP6 build, or GSS7/GJP6 for ordered dither')
    parser.add_argument('--compiler-image', default='gpu-gtk-ci-check-full')
    cases = parser.add_mutually_exclusive_group()
    cases.add_argument('--public-gles-vertex-feedback', action='store_true',
                       help='check interleaved and separate GLES vertex capture and primitives-written queries')
    cases.add_argument('--public-gl-visibility-sync', action='store_true',
                       help='check 1x/2x/4x attachmentless query counts and shared GL sync objects on two layers')
    cases.add_argument('--public-gles-typed-mrt', type=int, choices=range(len(TYPED_MRT_GROUPS)), action='append',
                       help='replay a typed four-target framebuffer group, repeat to share the Mesa build')
    cases.add_argument('--gallium-integer-arithmetic', nargs='+', choices=GRAPHICS_ARITHMETIC_CASES,
                       help='replay each integer case in both graphics stages on the shared resource model')
    cases.add_argument('--gallium-typed-rgb', action='store_true',
                       help='replay a draw to three packed RGB attachments and a four-channel float target')
    cases.add_argument('--gallium-resolve', choices=GALLIUM_RESOLVE_CASES, action='append',
                       help='replay a same-format Gallium resolve, repeat to share the Mesa build')
    cases.add_argument('--gallium-resolve-preflight', action='store_true',
                       help='check all Gallium resolve cases separately and after draws without device execution')
    cases.add_argument('--case', choices=CHECKED_GATHER_CASES, action='append',
                       help='repeat to replay multiple cases with the same compiled executor and Mesa frontend')
    cases.add_argument('--rendered-attachment', type=int, choices=(2, 4), action='append',
                       help='render and compute-sample the original attachment on one DUT')
    cases.add_argument('--public-gles-ordered-dither', action='store_true',
                       help='check a 4x GLES draw and resolve with GL_DITHER off and on using GSS7/GJP6')
    cases.add_argument('--indirect-draw-args', action='store_true',
                       help='verify the compute producer of both original indirect draw command layouts')
    cases.add_argument('--fp32', action='store_true', help='replay arithmetic from the original ESSL compute shader')
    cases.add_argument('--fp32-edges', action='store_true', help='replay fused and separate FP32 boundary cases')
    cases.add_argument('--half-packing', action='store_true', help='replay half packing from the original ESSL compute shader')
    cases.add_argument('--normalized-packing', action='store_true',
                       help='replay signed and unsigned 2x16 and 4x8 packing from original ESSL compute shaders')
    cases.add_argument('--integer-bitfields', nargs='*', choices=BITFIELD_CASES,
                       metavar='CASE', help='replay all ESSL bitfield operations or the named cases')
    cases.add_argument('--carry-borrow', action='store_true',
                       help='replay unsigned vector carry and borrow from original ESSL')
    cases.add_argument('--integer-minmax', action='store_true',
                       help='replay signed and unsigned vector minimum and maximum from original ESSL')
    cases.add_argument('--integer-abs-sign', action='store_true',
                       help='replay signed vector absolute value and sign from original ESSL')
    cases.add_argument('--gles-version-preflight', dest='gles_preflight', action='store_const',
                       const='--compute-uniform-preflight',
                       help='query the default Mesa GLES version using the combined graphics and compute discovery')
    cases.add_argument('--public-gles31-textures-preflight', dest='gles_preflight', action='store_const',
                       const='--gles31-combined-textures',
                       help='submit a combined texture draw through default GLES 3.1')
    cases.add_argument('--public-gles31-sampler-array-preflight', dest='gles_preflight', action='store_const',
                       const='--gles31-sampler-array',
                       help='submit a dynamically indexed sampler-array draw through default GLES 3.1')
    cases.add_argument('--public-gles31-runtime-gather-preflight', dest='gles_preflight', action='store_const',
                       const='--gles31-runtime-gather',
                       help='submit runtime and independent gather offsets through default GLES 3.1')
    for suffix in (*PUBLIC_IMAGE_MODES, INDIRECT_FAULT, INDIRECT_RECOVERY):
        for tail, dest in (('-preflight', 'gles_preflight'), ('', 'public_gles_compute')):
            cases.add_argument('--public-gles32-compute' + suffix + tail, dest=dest, action='store_const',
                               const='--gles32-compute-textures' + suffix,
                               help=f'submit core ESSL 3.20 {PUBLIC_COMPUTE_MODES[suffix]} through GLES 3.2')
    for suffix, description in PUBLIC_COMPUTE_MODES.items():
        option = '--public-gles31-compute' + suffix
        mode = '--gles31-compute-textures' + suffix
        dispatch = 'glDispatchComputeIndirect' if suffix in INDIRECT_COMPUTE_SUFFIXES else 'glDispatchCompute'
        cases.add_argument(option + '-preflight', dest='gles_preflight', action='store_const', const=mode,
                           help=f'check GLES 3.1 {description} submission through {dispatch}')
        cases.add_argument(option, dest='public_gles_compute', action='store_const', const=mode,
                           help=f'replay GLES 3.1 {description} on the shared model')
    cases.add_argument('--public-gles31-textures', action='store_true',
                       help='replay public GLES 3.1 buffer, multisample and gather textures on the shared model')
    cases.add_argument('--public-gles31-sampler-array', action='store_true',
                       help='replay a dynamically indexed public GLES 3.1 sampler array on the shared model')
    cases.add_argument('--public-gles31-runtime-gather', action='store_true',
                       help='replay runtime and independent public GLES 3.1 gather offsets on the shared model')
    cases.add_argument('--public-gles31-multisample-texture-fetch-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-multisample-texture-fetch',
                       help='submit a sampler2DMS fetch through default GLES 3.1')
    cases.add_argument('--public-gles31-multisample-texture-fetch', action='store_true',
                       help='replay a public GLES 3.1 sampler2DMS multisample texture fetch on the shared model')
    cases.add_argument('--public-gles31-cube-texture-fetch-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-cube-texture-fetch',
                       help='submit a samplerCube fetch through default GLES 3.1')
    cases.add_argument('--public-gles31-cube-texture-fetch', action='store_true',
                       help='replay a public GLES 3.1 samplerCube texture fetch on the shared model')
    cases.add_argument('--public-gles31-cube-array-texture-fetch-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-cube-array-texture-fetch',
                       help='submit a samplerCubeArray fetch through default GLES 3.1')
    cases.add_argument('--public-gles31-geometry-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-geometry-preflight',
                       help='link a geometry shader program through default GLES 3.1')
    cases.add_argument('--public-gles31-geometry-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-geometry-draw',
                       help='draw through default GLES 3.1 with a five-stage program')
    cases.add_argument('--public-gles31-raster-query-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-raster-query',
                       help='query raster ranges through default GLES 3.1')
    cases.add_argument('--public-gles31-resource-limits-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-resource-limits',
                       help='query resource limits through default GLES 3.1')
    cases.add_argument('--public-gles31-stage-interfaces-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-stage-interfaces',
                       help='query linked stage interfaces through default GLES 3.1')
    cases.add_argument('--public-gles31-cube-array-texture-fetch', action='store_true',
                       help='replay a public GLES 3.1 samplerCubeArray texture fetch on the shared model')
    cases.add_argument('--public-gles31-scissor-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-scissor-draw',
                       help='submit a scissored draw through default GLES 3.1')
    cases.add_argument('--public-gles31-scissor-draw', action='store_true',
                       help='replay a public GLES 3.1 scissored draw on the shared model')
    cases.add_argument('--public-gles31-scissor-clamp-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-scissor-clamp-draw',
                       help='submit a clamped scissor draw through default GLES 3.1')
    cases.add_argument('--public-gles31-scissor-clamp-draw', action='store_true',
                       help='replay a public GLES 3.1 clamped scissor draw on the shared model')
    cases.add_argument('--public-gles31-scissor-empty-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-scissor-empty-draw',
                       help='submit an empty scissor draw through default GLES 3.1')
    cases.add_argument('--public-gles31-scissor-empty-draw', action='store_true',
                       help='replay a public GLES 3.1 empty scissor draw on the shared model')
    cases.add_argument('--public-gles31-scissor-outside-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-scissor-outside-draw',
                       help='submit an outside scissor draw through default GLES 3.1')
    cases.add_argument('--public-gles31-scissor-outside-draw', action='store_true',
                       help='replay a public GLES 3.1 outside scissor draw on the shared model')
    cases.add_argument('--public-gles31-scissor-negative-origin-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-scissor-negative-origin-draw',
                       help='submit a negative-origin scissor draw through default GLES 3.1')
    cases.add_argument('--public-gles31-scissor-negative-origin-draw', action='store_true',
                       help='replay a public GLES 3.1 negative-origin scissor draw on the shared model')
    cases.add_argument('--public-gles31-viewport-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-viewport-draw',
                       help='submit a viewport-offset draw through default GLES 3.1')
    cases.add_argument('--public-gles31-viewport-draw', action='store_true',
                       help='replay a public GLES 3.1 viewport-offset draw on the shared model')
    cases.add_argument('--public-gles31-viewport-negative-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-viewport-negative-draw',
                       help='submit a negative-origin viewport draw through default GLES 3.1')
    cases.add_argument('--public-gles31-viewport-negative-draw', action='store_true',
                       help='replay a public GLES 3.1 negative-origin viewport draw on the shared model')
    cases.add_argument('--public-gles31-viewport-boundary-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-viewport-boundary-draw',
                       help='submit a maximum-origin viewport boundary draw through default GLES 3.1')
    cases.add_argument('--public-gles31-viewport-boundary-draw', action='store_true',
                       help='replay a public GLES 3.1 maximum-origin viewport boundary draw on the shared model')
    cases.add_argument('--public-gles31-viewport-min-origin-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-viewport-min-origin-draw',
                       help='submit a minimum-origin viewport boundary draw through default GLES 3.1')
    cases.add_argument('--public-gles31-viewport-min-origin-draw', action='store_true',
                       help='replay a public GLES 3.1 minimum-origin viewport boundary draw on the shared model')
    cases.add_argument('--public-gles31-viewport-clamp-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-viewport-clamp-draw',
                       help='submit an oversized viewport-clamp draw through default GLES 3.1')
    cases.add_argument('--public-gles31-viewport-clamp-draw', action='store_true',
                       help='replay a public GLES 3.1 oversized viewport-clamp draw on the shared model')
    cases.add_argument('--public-gles31-line-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-line-draw',
                       help='submit a line draw through default GLES 3.1')
    cases.add_argument('--public-gles31-line-draw', action='store_true',
                       help='replay a public GLES 3.1 line draw on the shared model')
    cases.add_argument('--public-gles31-line-endpoint-precision-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-line-endpoint-precision-draw',
                       help='submit a line endpoint precision draw through default GLES 3.1')
    cases.add_argument('--public-gles31-line-endpoint-precision-draw', action='store_true',
                       help='replay a public GLES 3.1 line endpoint precision draw on the shared model')
    cases.add_argument('--public-gles31-point-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-point-draw',
                       help='submit a point draw through default GLES 3.1')
    cases.add_argument('--public-gles31-point-draw', action='store_true',
                       help='replay a public GLES 3.1 point draw on the shared model')
    cases.add_argument('--public-gles31-point-subpixel-boundary-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-point-subpixel-boundary-draw',
                       help='submit a point subpixel-boundary draw through default GLES 3.1')
    cases.add_argument('--public-gles31-point-subpixel-boundary-draw', action='store_true',
                       help='replay a public GLES 3.1 point subpixel-boundary draw on the shared model')
    cases.add_argument('--public-gles31-point-size-clamp-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-point-size-clamp-draw',
                       help='submit a non-positive point-size clamp draw through default GLES 3.1')
    cases.add_argument('--public-gles31-point-size-clamp-draw', action='store_true',
                       help='replay a public GLES 3.1 non-positive point-size clamp draw on the shared model')
    cases.add_argument('--public-gles31-nan-point-size-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-nan-point-size-draw',
                       help='submit a NaN point-size clamp draw through default GLES 3.1')
    cases.add_argument('--public-gles31-nan-point-size-draw', action='store_true',
                       help='replay a public GLES 3.1 NaN point-size clamp draw on the shared model')
    cases.add_argument('--public-gles31-zero-point-size-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-zero-point-size-draw',
                       help='submit a zero point-size clamp draw through default GLES 3.1')
    cases.add_argument('--public-gles31-zero-point-size-draw', action='store_true',
                       help='replay a public GLES 3.1 zero point-size clamp draw on the shared model')
    cases.add_argument('--public-gles31-point-max-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-point-max-draw',
                       help='submit a maximum-point-size draw through default GLES 3.1')
    cases.add_argument('--public-gles31-point-max-draw', action='store_true',
                       help='replay a public GLES 3.1 maximum-point-size draw on the shared model')
    cases.add_argument('--public-gles31-point-sizes-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-point-sizes-draw',
                       help='submit a per-vertex point-size draw through default GLES 3.1')
    cases.add_argument('--public-gles31-point-sizes-draw', action='store_true',
                       help='replay a public GLES 3.1 per-vertex point-size draw on the shared model')
    cases.add_argument('--public-gles31-wide-line-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-wide-line-draw',
                       help='submit a wide-line draw through default GLES 3.1')
    cases.add_argument('--public-gles31-wide-line-draw', action='store_true',
                       help='replay a public GLES 3.1 wide-line draw on the shared model')
    cases.add_argument('--public-gles31-invalid-line-width-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-invalid-line-width-draw',
                       help='submit an invalid line-width rejection draw through default GLES 3.1')
    cases.add_argument('--public-gles31-invalid-line-width-draw', action='store_true',
                       help='replay a public GLES 3.1 invalid line-width rejection draw on the shared model')
    cases.add_argument('--public-gles31-wide-line-max-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-wide-line-max-draw',
                       help='submit a maximum-width line draw through default GLES 3.1')
    cases.add_argument('--public-gles31-wide-line-max-draw', action='store_true',
                       help='replay a public GLES 3.1 maximum-width line draw on the shared model')
    cases.add_argument('--public-gles31-polygon-offset-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-polygon-offset-draw',
                       help='submit a polygon-offset draw through default GLES 3.1')
    cases.add_argument('--public-gles31-polygon-offset-draw', action='store_true',
                       help='replay a public GLES 3.1 polygon-offset draw on the shared model')
    cases.add_argument('--public-gles31-polygon-offset-equal-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-polygon-offset-equal-draw',
                       help='submit an equal-depth polygon-offset draw through default GLES 3.1')
    cases.add_argument('--public-gles31-polygon-offset-equal-draw', action='store_true',
                       help='replay a public GLES 3.1 equal-depth polygon-offset draw on the shared model')
    cases.add_argument('--public-gles31-polygon-offset-subunit-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-polygon-offset-subunit-draw',
                       help='submit a subunit polygon-offset precision draw through default GLES 3.1')
    cases.add_argument('--public-gles31-polygon-offset-subunit-draw', action='store_true',
                       help='replay a public GLES 3.1 subunit polygon-offset precision draw on the shared model')
    cases.add_argument('--public-gles31-polygon-offset-factor-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-polygon-offset-factor-draw',
                       help='submit a factor-only polygon-offset draw through default GLES 3.1')
    cases.add_argument('--public-gles31-polygon-offset-factor-draw', action='store_true',
                       help='replay a public GLES 3.1 factor-only polygon-offset draw on the shared model')
    cases.add_argument('--public-gles31-polygon-offset-units-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-polygon-offset-units-draw',
                       help='submit a units-only polygon-offset draw through default GLES 3.1')
    cases.add_argument('--public-gles31-polygon-offset-units-draw', action='store_true',
                       help='replay a public GLES 3.1 units-only polygon-offset draw on the shared model')
    cases.add_argument('--public-gles31-polygon-offset-stencil-only-bypass-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-polygon-offset-stencil-only-bypass-draw',
                       help='submit a stencil-only polygon-offset bypass draw through default GLES 3.1')
    cases.add_argument('--public-gles31-polygon-offset-stencil-only-bypass-draw', action='store_true',
                       help='replay a public GLES 3.1 stencil-only polygon-offset bypass draw on the shared model')
    cases.add_argument('--public-gles31-d32f-polygon-offset-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-d32f-polygon-offset-draw',
                       help='submit a D32F polygon-offset draw through default GLES 3.1')
    cases.add_argument('--public-gles31-d32f-polygon-offset-draw', action='store_true',
                       help='replay a public GLES 3.1 D32F polygon-offset draw on the shared model')
    cases.add_argument('--public-gles31-polygon-offset-point-bypass-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-polygon-offset-point-bypass-draw',
                       help='submit a polygon-offset point-bypass draw through default GLES 3.1')
    cases.add_argument('--public-gles31-polygon-offset-point-bypass-draw', action='store_true',
                       help='replay a public GLES 3.1 polygon-offset point-bypass draw on the shared model')
    cases.add_argument('--public-gles31-polygon-offset-line-bypass-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-polygon-offset-line-bypass-draw',
                       help='submit a polygon-offset line-bypass draw through default GLES 3.1')
    cases.add_argument('--public-gles31-polygon-offset-line-bypass-draw', action='store_true',
                       help='replay a public GLES 3.1 polygon-offset line-bypass draw on the shared model')
    cases.add_argument('--public-gles31-polygon-offset-no-depth-bypass-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-polygon-offset-no-depth-bypass-draw',
                       help='submit a polygon-offset no-depth-bypass draw through default GLES 3.1')
    cases.add_argument('--public-gles31-polygon-offset-no-depth-bypass-draw', action='store_true',
                       help='replay a public GLES 3.1 polygon-offset no-depth-bypass draw on the shared model')
    cases.add_argument('--public-gles31-polygon-offset-frag-depth-bypass-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-polygon-offset-frag-depth-bypass-draw',
                       help='submit a polygon-offset frag-depth-bypass draw through default GLES 3.1')
    cases.add_argument('--public-gles31-polygon-offset-frag-depth-bypass-draw', action='store_true',
                       help='replay a public GLES 3.1 polygon-offset frag-depth-bypass draw on the shared model')
    cases.add_argument('--public-gles31-polygon-offset-positive-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-polygon-offset-positive-draw',
                       help='submit a positive polygon-offset draw through default GLES 3.1')
    cases.add_argument('--public-gles31-polygon-offset-positive-draw', action='store_true',
                       help='replay a public GLES 3.1 positive polygon-offset draw on the shared model')
    cases.add_argument('--public-gles31-polygon-offset-slope-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-polygon-offset-slope-draw',
                       help='submit a slope polygon-offset draw through default GLES 3.1')
    cases.add_argument('--public-gles31-polygon-offset-slope-draw', action='store_true',
                       help='replay a public GLES 3.1 slope-only polygon-offset draw on the shared model')
    cases.add_argument('--public-gles31-facing-cull-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-facing-cull-draw',
                       help='submit a facing-cull draw through default GLES 3.1')
    cases.add_argument('--public-gles31-facing-cull-draw', action='store_true',
                       help='replay a public GLES 3.1 facing-cull draw on the shared model')
    cases.add_argument('--public-gles31-base-vertex-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-base-vertex-draw',
                       help='submit a base-vertex draw through default GLES 3.1')
    cases.add_argument('--public-gles31-base-vertex-draw', action='store_true',
                       help='replay a public GLES 3.1 base-vertex draw on the shared model')
    cases.add_argument('--public-gles31-restart-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-restart-draw',
                       help='submit a primitive-restart draw through default GLES 3.1')
    cases.add_argument('--public-gles31-restart-draw', action='store_true',
                       help='replay a public GLES 3.1 primitive-restart draw on the shared model')
    cases.add_argument('--public-gles31-ubyte-restart-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-ubyte-restart-draw',
                       help='submit a ubyte primitive-restart draw through default GLES 3.1')
    cases.add_argument('--public-gles31-ubyte-restart-draw', action='store_true',
                       help='replay a public GLES 3.1 ubyte primitive-restart draw on the shared model')
    cases.add_argument('--public-gles31-ubyte-restart-offset-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-ubyte-restart-offset-draw',
                       help='submit a ubyte primitive-restart offset draw through default GLES 3.1')
    cases.add_argument('--public-gles31-ubyte-restart-offset-draw', action='store_true',
                       help='replay a public GLES 3.1 ubyte primitive-restart offset draw on the shared model')
    cases.add_argument('--public-gles31-instanced-restart-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-instanced-restart-draw',
                       help='submit an instanced ubyte primitive-restart draw through default GLES 3.1')
    cases.add_argument('--public-gles31-instanced-restart-draw', action='store_true',
                       help='replay a public GLES 3.1 instanced ubyte primitive-restart draw on the shared model')
    cases.add_argument('--public-gles31-uint-restart-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-uint-restart-draw',
                       help='submit a uint primitive-restart draw through default GLES 3.1')
    cases.add_argument('--public-gles31-uint-restart-draw', action='store_true',
                       help='replay a public GLES 3.1 uint primitive-restart draw on the shared model')
    cases.add_argument('--public-gles31-uint-restart-offset-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-uint-restart-offset-draw',
                       help='submit a uint restart/offset/base-vertex draw through default GLES 3.1')
    cases.add_argument('--public-gles31-uint-restart-offset-draw', action='store_true',
                       help='replay a public GLES 3.1 uint restart/offset/base-vertex draw on the shared model')
    cases.add_argument('--public-gles31-instanced-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-instanced-draw',
                       help='submit an instanced draw through default GLES 3.1')
    cases.add_argument('--public-gles31-instanced-draw', action='store_true',
                       help='replay a public GLES 3.1 instanced draw on the shared model')
    cases.add_argument('--public-gles31-first-vertex-instanced-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-first-vertex-instanced-draw',
                       help='submit a first-vertex instanced draw through default GLES 3.1')
    cases.add_argument('--public-gles31-first-vertex-instanced-draw', action='store_true',
                       help='replay a public GLES 3.1 first-vertex instanced draw on the shared model')
    cases.add_argument('--public-gles31-indexed-instanced-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-indexed-instanced-draw',
                       help='submit an indexed instanced draw through default GLES 3.1')
    cases.add_argument('--public-gles31-indexed-instanced-draw', action='store_true',
                       help='replay a public GLES 3.1 indexed instanced draw on the shared model')
    cases.add_argument('--public-gles31-combined-input-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-combined-input-draw',
                       help='submit a combined index, restart, base-vertex, instanced and divisor draw through default GLES 3.1')
    cases.add_argument('--public-gles31-combined-input-draw', action='store_true',
                       help='replay a public GLES 3.1 combined index, restart, base-vertex, instanced and divisor draw on the shared model')
    cases.add_argument('--public-gles31-divisor-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-divisor-draw',
                       help='submit a divisor-attribute draw through default GLES 3.1')
    cases.add_argument('--public-gles31-divisor-draw', action='store_true',
                       help='replay a public GLES 3.1 divisor-attribute draw on the shared model')
    cases.add_argument('--public-gles31-depth-range-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-depth-range-draw',
                       help='submit a depth-range draw through default GLES 3.1')
    cases.add_argument('--public-gles31-depth-range-draw', action='store_true',
                       help='replay a public GLES 3.1 depth-range draw on the shared model')
    cases.add_argument('--public-gles31-depth-range-reversed-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-depth-range-reversed-draw',
                       help='submit a reversed depth-range draw through default GLES 3.1')
    cases.add_argument('--public-gles31-depth-range-reversed-draw', action='store_true',
                       help='replay a public GLES 3.1 reversed depth-range draw on the shared model')
    cases.add_argument('--public-gles31-depth-range-clamp-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-depth-range-clamp-draw',
                       help='submit a clamped depth-range draw through default GLES 3.1')
    cases.add_argument('--public-gles31-depth-range-clamp-draw', action='store_true',
                       help='replay a public GLES 3.1 clamped depth-range draw on the shared model')
    cases.add_argument('--public-gles31-vec3-attribute-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-vec3-attribute-draw',
                       help='submit a vec3-attribute draw through default GLES 3.1')
    cases.add_argument('--public-gles31-vec3-attribute-draw', action='store_true',
                       help='replay a public GLES 3.1 vec3-attribute draw on the shared model')
    cases.add_argument('--public-gles31-vec2-attribute-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-vec2-attribute-draw',
                       help='submit a vec2-attribute draw through default GLES 3.1')
    cases.add_argument('--public-gles31-vec2-attribute-draw', action='store_true',
                       help='replay a public GLES 3.1 vec2-attribute draw on the shared model')
    cases.add_argument('--public-gles31-uint-index-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-uint-index-draw',
                       help='submit a uint-index draw through default GLES 3.1')
    cases.add_argument('--public-gles31-uint-index-draw', action='store_true',
                       help='replay a public GLES 3.1 uint-index draw on the shared model')
    cases.add_argument('--public-gles31-ubyte-index-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-ubyte-index-draw',
                       help='submit a ubyte-index draw through default GLES 3.1')
    cases.add_argument('--public-gles31-ubyte-index-draw', action='store_true',
                       help='replay a public GLES 3.1 ubyte-index draw on the shared model')
    cases.add_argument('--public-gles31-invalid-index-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-invalid-index-draw',
                       help='submit an invalid index-draw rejection through default GLES 3.1')
    cases.add_argument('--public-gles31-invalid-index-draw', action='store_true',
                       help='replay a public GLES 3.1 invalid index-draw rejection on the shared model')
    cases.add_argument('--public-gles31-invalid-instanced-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-invalid-instanced-draw',
                       help='submit an invalid instanced draw rejection through default GLES 3.1')
    cases.add_argument('--public-gles31-invalid-instanced-draw', action='store_true',
                       help='replay a public GLES 3.1 invalid instanced draw rejection on the shared model')
    cases.add_argument('--public-gles31-normalized-attribute-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-normalized-attribute-draw',
                       help='submit a normalized-attribute draw through default GLES 3.1')
    cases.add_argument('--public-gles31-normalized-attribute-draw', action='store_true',
                       help='replay a public GLES 3.1 normalized-attribute draw on the shared model')
    cases.add_argument('--public-gles31-offset-normalized-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-offset-normalized-draw',
                       help='submit an offset and normalized attribute draw through default GLES 3.1')
    cases.add_argument('--public-gles31-offset-normalized-draw', action='store_true',
                       help='replay a public GLES 3.1 offset and normalized attribute draw on the shared model')
    cases.add_argument('--public-gles31-normalized-divisor-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-normalized-divisor-draw',
                       help='submit a normalized attribute divisor draw through default GLES 3.1')
    cases.add_argument('--public-gles31-normalized-divisor-draw', action='store_true',
                       help='replay a public GLES 3.1 normalized attribute divisor draw on the shared model')
    cases.add_argument('--public-gles31-mixed-attributes-divisor-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-mixed-attributes-divisor-draw',
                       help='submit a mixed-format attributes divisor draw through default GLES 3.1')
    cases.add_argument('--public-gles31-mixed-attributes-divisor-draw', action='store_true',
                       help='replay a public GLES 3.1 mixed-format attributes divisor draw on the shared model')
    cases.add_argument('--public-gles31-offset-normalized-divisor-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-offset-normalized-divisor-draw',
                       help='submit an offset normalized attribute divisor draw through default GLES 3.1')
    cases.add_argument('--public-gles31-offset-normalized-divisor-draw', action='store_true',
                       help='replay a public GLES 3.1 offset normalized attribute divisor draw on the shared model')
    cases.add_argument('--public-gles31-divisor2-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-divisor2-draw',
                       help='submit a divisor-2 draw through default GLES 3.1')
    cases.add_argument('--public-gles31-divisor2-draw', action='store_true',
                       help='replay a public GLES 3.1 divisor-2 draw on the shared model')
    cases.add_argument('--public-gles31-s8-normalized-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-s8-normalized-draw',
                       help='submit an s8-normalized draw through default GLES 3.1')
    cases.add_argument('--public-gles31-s8-normalized-draw', action='store_true',
                       help='replay a public GLES 3.1 s8-normalized draw on the shared model')
    cases.add_argument('--public-gles31-f16-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-f16-draw',
                       help='submit an f16 draw through default GLES 3.1')
    cases.add_argument('--public-gles31-f16-draw', action='store_true',
                       help='replay a public GLES 3.1 f16 draw on the shared model')
    cases.add_argument('--public-gles31-s8-raw-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-s8-raw-draw',
                       help='submit an s8-raw draw through default GLES 3.1')
    cases.add_argument('--public-gles31-s8-raw-draw', action='store_true',
                       help='replay a public GLES 3.1 s8-raw draw on the shared model')
    cases.add_argument('--public-gles31-u8-raw-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-u8-raw-draw',
                       help='submit a u8-raw draw through default GLES 3.1')
    cases.add_argument('--public-gles31-u8-raw-draw', action='store_true',
                       help='replay a public GLES 3.1 u8-raw draw on the shared model')
    cases.add_argument('--public-gles31-unorm16-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-unorm16-draw',
                       help='submit a unorm16 draw through default GLES 3.1')
    cases.add_argument('--public-gles31-unorm16-draw', action='store_true',
                       help='replay a public GLES 3.1 unorm16 draw on the shared model')
    cases.add_argument('--public-gles31-snorm16-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-snorm16-draw',
                       help='submit a snorm16 draw through default GLES 3.1')
    cases.add_argument('--public-gles31-snorm16-draw', action='store_true',
                       help='replay a public GLES 3.1 snorm16 draw on the shared model')
    cases.add_argument('--public-gles31-s16-raw-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-s16-raw-draw',
                       help='submit an s16-raw draw through default GLES 3.1')
    cases.add_argument('--public-gles31-s16-raw-draw', action='store_true',
                       help='replay a public GLES 3.1 s16-raw draw on the shared model')
    cases.add_argument('--public-gles31-u16-raw-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-u16-raw-draw',
                       help='submit a u16-raw draw through default GLES 3.1')
    cases.add_argument('--public-gles31-u16-raw-draw', action='store_true',
                       help='replay a public GLES 3.1 u16-raw draw on the shared model')
    cases.add_argument('--public-gles31-u32-raw-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-u32-raw-draw',
                       help='submit a u32-raw draw through default GLES 3.1')
    cases.add_argument('--public-gles31-u32-raw-draw', action='store_true',
                       help='replay a public GLES 3.1 u32-raw draw on the shared model')
    cases.add_argument('--public-gles31-s32-raw-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-s32-raw-draw',
                       help='submit an s32-raw draw through default GLES 3.1')
    cases.add_argument('--public-gles31-s32-raw-draw', action='store_true',
                       help='replay a public GLES 3.1 s32-raw draw on the shared model')
    cases.add_argument('--public-gles31-unorm32-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-unorm32-draw',
                       help='submit a unorm32 draw through default GLES 3.1')
    cases.add_argument('--public-gles31-unorm32-draw', action='store_true',
                       help='replay a public GLES 3.1 unorm32 draw on the shared model')
    cases.add_argument('--public-gles31-snorm32-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-snorm32-draw',
                       help='submit a snorm32 draw through default GLES 3.1')
    cases.add_argument('--public-gles31-snorm32-draw', action='store_true',
                       help='replay a public GLES 3.1 snorm32 draw on the shared model')
    cases.add_argument('--public-gles31-unorm2101010-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-unorm2101010-draw',
                       help='submit a unorm2101010 draw through default GLES 3.1')
    cases.add_argument('--public-gles31-unorm2101010-draw', action='store_true',
                       help='replay a public GLES 3.1 unorm2101010 draw on the shared model')
    cases.add_argument('--public-gles31-uint2101010-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-uint2101010-draw',
                       help='submit a uint2101010 draw through default GLES 3.1')
    cases.add_argument('--public-gles31-uint2101010-draw', action='store_true',
                       help='replay a public GLES 3.1 uint2101010 draw on the shared model')
    cases.add_argument('--public-gles31-fixed16-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-fixed16-draw',
                       help='submit a fixed16 draw through default GLES 3.1')
    cases.add_argument('--public-gles31-fixed16-draw', action='store_true',
                       help='replay a public GLES 3.1 fixed16 draw on the shared model')
    cases.add_argument('--public-gles31-mediump-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-mediump-draw',
                       help='submit a mediump draw through default GLES 3.1')
    cases.add_argument('--public-gles31-mediump-draw', action='store_true',
                       help='replay a public GLES 3.1 mediump draw on the shared model')
    cases.add_argument('--public-gles31-uniform-block-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-uniform-block-draw',
                       help='submit a uniform-block draw through default GLES 3.1')
    cases.add_argument('--public-gles31-uniform-block-draw', action='store_true',
                       help='replay a public GLES 3.1 uniform-block draw on the shared model')
    cases.add_argument('--public-gles31-vertex-uniform-block-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-vertex-uniform-block-draw',
                       help='submit a vertex-uniform-block draw through default GLES 3.1')
    cases.add_argument('--public-gles31-vertex-uniform-block-draw', action='store_true',
                       help='replay a public GLES 3.1 vertex-uniform-block draw on the shared model')
    cases.add_argument('--public-gles31-uploads-preflight', dest='gles_preflight', action='store_const',
                       const='--gles31-uploads', help='check all five uncompressed texture groups with one Mesa build')
    for option, description in GLES_RESOURCE_DRAWS.items():
        public = '--public-' + option[2:]
        version = '3.2' if option.startswith('--gles32-') else '3.1'
        cases.add_argument(public + '-preflight', dest='gles_preflight',
                           action='store_const', const=option, help=f'submit a GLES {version} draw with {description}')
        cases.add_argument(public, dest='gles_resource_draw',
                           action='store_const', const=option, help=f'replay a GLES {version} draw with {description}')
    cases.add_argument('--public-gles31-full-resource-combo-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-full-resource-combo-draw',
                       help='submit a combined ordinary-resource draw through default GLES 3.1')
    cases.add_argument('--public-gles31-full-resource-combo-draw', action='store_true',
                       help='replay a public GLES 3.1 combined ordinary-resource draw on the shared model')
    cases.add_argument('--public-gles31-ubo-alias-limit-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-ubo-alias-limit-draw',
                       help='submit a uniform-buffer alias and binding-limit draw through default GLES 3.1')
    cases.add_argument('--public-gles31-ubo-alias-limit-draw', action='store_true',
                       help='replay a public GLES 3.1 uniform-buffer alias and binding-limit draw on the shared model')
    cases.add_argument('--public-gles31-edge-tie-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-edge-tie-draw',
                       help='submit an edge-tie draw through default GLES 3.1')
    cases.add_argument('--public-gles31-edge-tie-draw', action='store_true',
                       help='replay a public GLES 3.1 edge-tie draw on the shared model')
    cases.add_argument('--public-gles31-fragcoord-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-fragcoord-draw',
                       help='submit a fragcoord draw through default GLES 3.1')
    cases.add_argument('--public-gles31-fragcoord-draw', action='store_true',
                       help='replay a public GLES 3.1 fragcoord draw on the shared model')
    cases.add_argument('--public-gles31-discard-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-discard-draw',
                       help='submit a discard draw through default GLES 3.1')
    cases.add_argument('--public-gles31-discard-draw', action='store_true',
                       help='replay a public GLES 3.1 discard draw on the shared model')
    cases.add_argument('--public-gles31-pointcoord-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-pointcoord-draw',
                       help='submit a pointcoord draw through default GLES 3.1')
    cases.add_argument('--public-gles31-pointcoord-draw', action='store_true',
                       help='replay a public GLES 3.1 pointcoord draw on the shared model')
    cases.add_argument('--public-gles31-index-offset-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-index-offset-draw',
                       help='submit an index-offset draw through default GLES 3.1')
    cases.add_argument('--public-gles31-index-offset-draw', action='store_true',
                       help='replay a public GLES 3.1 index-offset draw on the shared model')
    cases.add_argument('--public-gles31-uint-index-offset-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-uint-index-offset-draw',
                       help='submit a uint index-offset base-vertex draw through default GLES 3.1')
    cases.add_argument('--public-gles31-uint-index-offset-draw', action='store_true',
                       help='replay a public GLES 3.1 uint index-offset base-vertex draw on the shared model')
    cases.add_argument('--public-gles31-indexed-strip-offset-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-indexed-strip-offset-draw',
                       help='submit an indexed triangle-strip offset base-vertex draw through default GLES 3.1')
    cases.add_argument('--public-gles31-indexed-strip-offset-draw', action='store_true',
                       help='replay a public GLES 3.1 indexed triangle-strip offset base-vertex draw on the shared model')
    cases.add_argument('--public-gles31-lowp-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-lowp-draw',
                       help='submit a lowp draw through default GLES 3.1')
    cases.add_argument('--public-gles31-lowp-draw', action='store_true',
                       help='replay a public GLES 3.1 lowp draw on the shared model')
    cases.add_argument('--public-gles31-frontfacing-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-frontfacing-draw',
                       help='submit a frontfacing draw through default GLES 3.1')
    cases.add_argument('--public-gles31-frontfacing-draw', action='store_true',
                       help='replay a public GLES 3.1 frontfacing draw on the shared model')
    cases.add_argument('--public-gles31-s32-pure-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-s32-pure-draw',
                       help='submit an s32-pure draw through default GLES 3.1')
    cases.add_argument('--public-gles31-s32-pure-draw', action='store_true',
                       help='replay a public GLES 3.1 s32-pure draw on the shared model')
    cases.add_argument('--public-gles31-u32-pure-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-u32-pure-draw',
                       help='submit a u32-pure draw through default GLES 3.1')
    cases.add_argument('--public-gles31-u32-pure-draw', action='store_true',
                       help='replay a public GLES 3.1 u32-pure draw on the shared model')
    cases.add_argument('--public-gles31-u16-pure-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-u16-pure-draw',
                       help='submit a u16-pure draw through default GLES 3.1')
    cases.add_argument('--public-gles31-u16-pure-draw', action='store_true',
                       help='replay a public GLES 3.1 u16-pure draw on the shared model')
    cases.add_argument('--public-gles31-s16-pure-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-s16-pure-draw',
                       help='submit an s16-pure draw through default GLES 3.1')
    cases.add_argument('--public-gles31-s16-pure-draw', action='store_true',
                       help='replay a public GLES 3.1 s16-pure draw on the shared model')
    cases.add_argument('--public-gles31-u8-pure-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-u8-pure-draw',
                       help='submit a u8-pure draw through default GLES 3.1')
    cases.add_argument('--public-gles31-u8-pure-draw', action='store_true',
                       help='replay a public GLES 3.1 u8-pure draw on the shared model')
    cases.add_argument('--public-gles31-s8-pure-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-s8-pure-draw',
                       help='submit an s8-pure draw through default GLES 3.1')
    cases.add_argument('--public-gles31-s8-pure-draw', action='store_true',
                       help='replay a public GLES 3.1 s8-pure draw on the shared model')
    cases.add_argument('--public-gles31-depth-greater-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-depth-greater-draw',
                       help='submit a depth-greater draw through default GLES 3.1')
    cases.add_argument('--public-gles31-depth-greater-draw', action='store_true',
                       help='replay a public GLES 3.1 depth-greater draw on the shared model')
    cases.add_argument('--public-gles31-invalid-depth-state-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-invalid-depth-state-draw',
                       help='submit an invalid depth state rejection draw through default GLES 3.1')
    cases.add_argument('--public-gles31-invalid-depth-state-draw', action='store_true',
                       help='replay a public GLES 3.1 invalid depth state rejection draw on the shared model')
    cases.add_argument('--public-gles31-depth-always-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-depth-always-draw',
                       help='submit a depth-always draw through default GLES 3.1')
    cases.add_argument('--public-gles31-depth-always-draw', action='store_true',
                       help='replay a public GLES 3.1 depth-always draw on the shared model')
    cases.add_argument('--public-gles31-depth-never-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-depth-never-draw',
                       help='submit a depth-never draw through default GLES 3.1')
    cases.add_argument('--public-gles31-depth-never-draw', action='store_true',
                       help='replay a public GLES 3.1 depth-never draw on the shared model')
    cases.add_argument('--public-gles31-depth-notequal-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-depth-notequal-draw',
                       help='submit a depth-notequal draw through default GLES 3.1')
    cases.add_argument('--public-gles31-depth-notequal-draw', action='store_true',
                       help='replay a public GLES 3.1 depth-notequal draw on the shared model')
    cases.add_argument('--public-gles31-depth-gequal-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-depth-gequal-draw',
                       help='submit a depth-gequal draw through default GLES 3.1')
    cases.add_argument('--public-gles31-depth-gequal-draw', action='store_true',
                       help='replay a public GLES 3.1 depth-gequal draw on the shared model')
    cases.add_argument('--public-gles31-depth-lequal-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-depth-lequal-draw',
                       help='submit a depth-lequal draw through default GLES 3.1')
    cases.add_argument('--public-gles31-depth-lequal-draw', action='store_true',
                       help='replay a public GLES 3.1 depth-lequal draw on the shared model')
    cases.add_argument('--public-gles31-depth-equal-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-depth-equal-draw',
                       help='submit a depth-equal draw through default GLES 3.1')
    cases.add_argument('--public-gles31-depth-equal-draw', action='store_true',
                       help='replay a public GLES 3.1 depth-equal draw on the shared model')
    cases.add_argument('--public-gles31-depth-write-mask-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-depth-write-mask-draw',
                       help='submit a masked depth-write draw through default GLES 3.1')
    cases.add_argument('--public-gles31-depth-write-mask-draw', action='store_true',
                       help='replay a public GLES 3.1 masked depth-write draw on the shared model')
    cases.add_argument('--public-gles31-d24-depth-quantization-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-d24-depth-quantization-draw',
                       help='submit a D24 depth-quantization draw through default GLES 3.1')
    cases.add_argument('--public-gles31-d24-depth-quantization-draw', action='store_true',
                       help='replay a public GLES 3.1 D24 depth-quantization draw on the shared model')
    cases.add_argument('--public-gles31-color-mask-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-color-mask-draw',
                       help='submit a masked color-write draw through default GLES 3.1')
    cases.add_argument('--public-gles31-color-mask-draw', action='store_true',
                       help='replay a public GLES 3.1 masked color-write draw on the shared model')
    cases.add_argument('--public-gles31-color-mask-zero-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-color-mask-zero-draw',
                       help='submit a zero color-write mask draw through default GLES 3.1')
    cases.add_argument('--public-gles31-color-mask-zero-draw', action='store_true',
                       help='replay a public GLES 3.1 zero color-write mask draw on the shared model')
    cases.add_argument('--public-gles31-blend-minmax-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-minmax-draw',
                       help='submit a separate MIN/MAX blend draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-minmax-draw', action='store_true',
                       help='replay a public GLES 3.1 separate MIN/MAX blend draw on the shared model')
    cases.add_argument('--public-gles31-blend-dst-color-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-dst-color-draw',
                       help='submit a destination-colour blend draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-dst-color-draw', action='store_true',
                       help='replay a public GLES 3.1 destination-colour blend draw on the shared model')
    cases.add_argument('--public-gles31-blend-src-color-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-src-color-draw',
                       help='submit a source-colour blend draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-src-color-draw', action='store_true',
                       help='replay a public GLES 3.1 source-colour blend draw on the shared model')
    cases.add_argument('--public-gles31-blend-inv-src-color-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-inv-src-color-draw',
                       help='submit an inverse source-colour blend draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-inv-src-color-draw', action='store_true',
                       help='replay a public GLES 3.1 inverse source-colour blend draw on the shared model')
    cases.add_argument('--public-gles31-blend-dst-alpha-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-dst-alpha-draw',
                       help='submit a destination-alpha blend draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-dst-alpha-draw', action='store_true',
                       help='replay a public GLES 3.1 destination-alpha blend draw on the shared model')
    cases.add_argument('--public-gles31-blend-inv-dst-alpha-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-inv-dst-alpha-draw',
                       help='submit an inverse destination-alpha blend draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-inv-dst-alpha-draw', action='store_true',
                       help='replay a public GLES 3.1 inverse destination-alpha blend draw on the shared model')
    cases.add_argument('--public-gles31-blend-src-alpha-fract-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-src-alpha-fract-draw',
                       help='submit a fractional source-alpha blend draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-src-alpha-fract-draw', action='store_true',
                       help='replay a public GLES 3.1 fractional source-alpha blend draw on the shared model')
    cases.add_argument('--public-gles31-blend-alpha-subtract-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-alpha-subtract-draw',
                       help='submit a separate ADD/SUBTRACT blend draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-alpha-subtract-draw', action='store_true',
                       help='replay a public GLES 3.1 separate ADD/SUBTRACT blend draw on the shared model')
    cases.add_argument('--public-gles31-blend-reverse-subtract-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-reverse-subtract-draw',
                       help='submit a reverse subtract blend draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-reverse-subtract-draw', action='store_true',
                       help='replay a public GLES 3.1 reverse subtract blend draw on the shared model')
    cases.add_argument('--public-gles31-blend-reverse-alpha-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-reverse-alpha-draw',
                       help='submit a separate ADD/REVERSE_SUBTRACT blend draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-reverse-alpha-draw', action='store_true',
                       help='replay a public GLES 3.1 separate ADD/REVERSE_SUBTRACT blend draw on the shared model')
    cases.add_argument('--public-gles31-blend-inv-dst-color-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-inv-dst-color-draw',
                       help='submit an inverse destination-colour blend draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-inv-dst-color-draw', action='store_true',
                       help='replay a public GLES 3.1 inverse destination-colour blend draw on the shared model')
    cases.add_argument('--public-gles31-blend-src-alpha-saturate-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-src-alpha-saturate-draw',
                       help='submit a source-alpha-saturate blend draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-src-alpha-saturate-draw', action='store_true',
                       help='replay a public GLES 3.1 source-alpha-saturate blend draw on the shared model')
    cases.add_argument('--public-gles31-blend-cull-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-cull-draw',
                       help='submit an additive blend and back-face cull draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-cull-draw', action='store_true',
                       help='replay a public GLES 3.1 additive blend and back-face cull draw on the shared model')
    cases.add_argument('--public-gles31-blend-depth-stencil-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-depth-stencil-draw',
                       help='submit an additive blend, depth and stencil combo draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-depth-stencil-draw', action='store_true',
                       help='replay a public GLES 3.1 additive blend, depth and stencil combo draw on the shared model')
    cases.add_argument('--public-gles31-blend-alpha-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-alpha-draw',
                       help='submit a source-alpha blend draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-alpha-draw', action='store_true',
                       help='replay a public GLES 3.1 source-alpha blend draw on the shared model')
    cases.add_argument('--public-gles31-invalid-vertex-binding-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-invalid-vertex-binding-draw',
                       help='submit an invalid vertex binding rejection draw through default GLES 3.1')
    cases.add_argument('--public-gles31-invalid-vertex-binding-draw', action='store_true',
                       help='replay a public GLES 3.1 invalid vertex binding rejection draw on the shared model')
    cases.add_argument('--public-gles31-invalid-attribute-binding-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-invalid-attribute-binding-draw',
                       help='submit an invalid attribute binding rejection draw through default GLES 3.1')
    cases.add_argument('--public-gles31-invalid-attribute-binding-draw', action='store_true',
                       help='replay a public GLES 3.1 invalid attribute binding rejection draw on the shared model')
    cases.add_argument('--public-gles31-invalid-attribute-state-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-invalid-attribute-state-draw',
                       help='submit an invalid attribute state rejection draw through default GLES 3.1')
    cases.add_argument('--public-gles31-invalid-attribute-state-draw', action='store_true',
                       help='replay a public GLES 3.1 invalid attribute state rejection draw on the shared model')
    cases.add_argument('--public-gles31-additive-blend-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-additive-blend-draw',
                       help='submit an additive blend draw through default GLES 3.1')
    cases.add_argument('--public-gles31-additive-blend-draw', action='store_true',
                       help='replay a public GLES 3.1 additive blend draw on the shared model')
    cases.add_argument('--public-gles31-blend-separate-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-separate-draw',
                       help='submit a separate blend draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-separate-draw', action='store_true',
                       help='replay a public GLES 3.1 separate blend draw on the shared model')
    cases.add_argument('--public-gles31-blend-constant-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-constant-draw',
                       help='submit a constant blend draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-constant-draw', action='store_true',
                       help='replay a public GLES 3.1 constant blend draw on the shared model')
    cases.add_argument('--public-gles31-blend-color-clamp-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-color-clamp-draw',
                       help='submit a blend-color clamp draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-color-clamp-draw', action='store_true',
                       help='replay a public GLES 3.1 blend-color clamp draw on the shared model')
    cases.add_argument('--public-gles31-blend-constant-alpha-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-constant-alpha-draw',
                       help='submit a constant-alpha blend draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-constant-alpha-draw', action='store_true',
                       help='replay a public GLES 3.1 constant-alpha blend draw on the shared model')
    cases.add_argument('--public-gles31-blend-inv-constant-color-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-inv-constant-color-draw',
                       help='submit an inverse constant-colour blend draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-inv-constant-color-draw', action='store_true',
                       help='replay a public GLES 3.1 inverse constant-colour blend draw on the shared model')
    cases.add_argument('--public-gles31-blend-inv-constant-alpha-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-inv-constant-alpha-draw',
                       help='submit an inverse constant-alpha blend draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-inv-constant-alpha-draw', action='store_true',
                       help='replay a public GLES 3.1 inverse constant-alpha blend draw on the shared model')
    cases.add_argument('--public-gles31-blend-mask-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-mask-draw',
                       help='submit a blend with color mask draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-mask-draw', action='store_true',
                       help='replay a public GLES 3.1 blend with color mask draw on the shared model')
    cases.add_argument('--public-gles31-blend-subtract-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-subtract-draw',
                       help='submit a subtract blend draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-subtract-draw', action='store_true',
                       help='replay a public GLES 3.1 subtract blend draw on the shared model')
    cases.add_argument('--public-gles31-blend-depth-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-depth-draw',
                       help='submit a blend and depth draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-depth-draw', action='store_true',
                       help='replay a public GLES 3.1 blend and depth draw on the shared model')
    cases.add_argument('--public-gles31-blend-depth-scissor-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-depth-scissor-draw',
                       help='submit a blend, depth and scissor draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-depth-scissor-draw', action='store_true',
                       help='replay a public GLES 3.1 blend, depth and scissor draw on the shared model')
    cases.add_argument('--public-gles31-stencil-test-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-stencil-test-draw',
                       help='submit a stencil test draw through default GLES 3.1')
    cases.add_argument('--public-gles31-stencil-test-draw', action='store_true',
                       help='replay a public GLES 3.1 stencil test draw on the shared model')
    cases.add_argument('--public-gles31-stencil-always-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-stencil-always-draw',
                       help='submit a stencil-always draw through default GLES 3.1')
    cases.add_argument('--public-gles31-stencil-always-draw', action='store_true',
                       help='replay a public GLES 3.1 stencil-always draw on the shared model')
    cases.add_argument('--public-gles31-stencil-scissor-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-stencil-scissor-draw',
                       help='submit a stencil and scissor combo draw through default GLES 3.1')
    cases.add_argument('--public-gles31-stencil-scissor-draw', action='store_true',
                       help='replay a public GLES 3.1 stencil and scissor combo draw on the shared model')
    cases.add_argument('--public-gles31-stencil-lequal-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-stencil-lequal-draw',
                       help='submit a stencil LEQUAL test draw through default GLES 3.1')
    cases.add_argument('--public-gles31-stencil-lequal-draw', action='store_true',
                       help='replay a public GLES 3.1 stencil LEQUAL test draw on the shared model')
    cases.add_argument('--public-gles31-stencil-gequal-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-stencil-gequal-draw',
                       help='submit a stencil GEQUAL test draw through default GLES 3.1')
    cases.add_argument('--public-gles31-stencil-gequal-draw', action='store_true',
                       help='replay a public GLES 3.1 stencil GEQUAL test draw on the shared model')
    cases.add_argument('--public-gles31-stencil-greater-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-stencil-greater-draw',
                       help='submit a stencil GREATER test draw through default GLES 3.1')
    cases.add_argument('--public-gles31-stencil-greater-draw', action='store_true',
                       help='replay a public GLES 3.1 stencil GREATER test draw on the shared model')
    cases.add_argument('--public-gles31-stencil-less-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-stencil-less-draw',
                       help='submit a stencil LESS test draw through default GLES 3.1')
    cases.add_argument('--public-gles31-stencil-less-draw', action='store_true',
                       help='replay a public GLES 3.1 stencil LESS test draw on the shared model')
    cases.add_argument('--public-gles31-stencil-notequal-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-stencil-notequal-draw',
                       help='submit a stencil NOTEQUAL test draw through default GLES 3.1')
    cases.add_argument('--public-gles31-stencil-notequal-draw', action='store_true',
                       help='replay a public GLES 3.1 stencil NOTEQUAL test draw on the shared model')
    cases.add_argument('--public-gles31-invalid-stencil-state-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-invalid-stencil-state-draw',
                       help='submit an invalid stencil state rejection draw through default GLES 3.1')
    cases.add_argument('--public-gles31-invalid-stencil-state-draw', action='store_true',
                       help='replay a public GLES 3.1 invalid stencil state rejection draw on the shared model')
    cases.add_argument('--public-gles31-stencil-two-sided-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-stencil-two-sided-draw',
                       help='submit a two-sided stencil draw through default GLES 3.1')
    cases.add_argument('--public-gles31-stencil-two-sided-draw', action='store_true',
                       help='replay a public GLES 3.1 two-sided stencil draw on the shared model')
    cases.add_argument('--public-gles31-stencil-ops-wrap-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-stencil-ops-wrap-draw',
                       help='submit a stencil wrap-op draw through default GLES 3.1')
    cases.add_argument('--public-gles31-stencil-ops-wrap-draw', action='store_true',
                       help='replay a public GLES 3.1 stencil wrap-op draw on the shared model')
    cases.add_argument('--public-gles31-blend-stencil-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-blend-stencil-draw',
                       help='submit an additive blend and stencil draw through default GLES 3.1')
    cases.add_argument('--public-gles31-blend-stencil-draw', action='store_true',
                       help='replay a public GLES 3.1 additive blend and stencil draw on the shared model')
    cases.add_argument('--public-gles31-depth-stencil-combo-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-depth-stencil-combo-draw',
                       help='submit a depth and stencil test combo draw through default GLES 3.1')
    cases.add_argument('--public-gles31-depth-stencil-combo-draw', action='store_true',
                       help='replay a public GLES 3.1 depth and stencil test combo draw on the shared model')
    cases.add_argument('--public-gles31-depth-stencil-scissor-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-depth-stencil-scissor-draw',
                       help='submit a depth, stencil and scissor combo draw through default GLES 3.1')
    cases.add_argument('--public-gles31-depth-stencil-scissor-draw', action='store_true',
                       help='replay a public GLES 3.1 depth, stencil and scissor combo draw on the shared model')
    cases.add_argument('--public-gles31-invalid-blend-state-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-invalid-blend-state-draw',
                       help='submit an invalid blend state rejection draw through default GLES 3.1')
    cases.add_argument('--public-gles31-invalid-blend-state-draw', action='store_true',
                       help='replay a public GLES 3.1 invalid blend state rejection draw on the shared model')
    cases.add_argument('--public-gles31-four-attachments-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-four-attachments-draw',
                       help='submit a four-color-attachment draw through default GLES 3.1')
    cases.add_argument('--public-gles31-four-attachments-draw', action='store_true',
                       help='replay a public GLES 3.1 four-color-attachment draw on the shared model')
    cases.add_argument('--public-gles31-four-attachments-scissor-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-four-attachments-scissor-draw',
                       help='submit a scissored four-color-attachment draw through default GLES 3.1')
    cases.add_argument('--public-gles31-four-attachments-scissor-draw', action='store_true',
                       help='replay a public GLES 3.1 scissored four-color-attachment draw on the shared model')
    cases.add_argument('--public-gles31-four-attachments-blend-depth-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-four-attachments-blend-depth-draw',
                       help='submit a four-color-attachment blend and depth draw through default GLES 3.1')
    cases.add_argument('--public-gles31-four-attachments-blend-depth-draw', action='store_true',
                       help='replay a public GLES 3.1 four-attachment blend and depth draw on the shared model')
    cases.add_argument('--public-gles31-four-attachments-blend-depth-stencil-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-four-attachments-blend-depth-stencil-draw',
                       help='submit a four-color-attachment blend, depth and stencil draw through default GLES 3.1')
    cases.add_argument('--public-gles31-four-attachments-blend-depth-stencil-draw', action='store_true',
                       help='replay a public GLES 3.1 four-attachment blend, depth and stencil draw on the shared model')
    cases.add_argument('--public-gles31-four-attachments-blend-depth-scissor-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-four-attachments-blend-depth-scissor-draw',
                       help='submit a four-color-attachment blend, depth and scissor draw through default GLES 3.1')
    cases.add_argument('--public-gles31-four-attachments-blend-depth-scissor-draw', action='store_true',
                       help='replay a public GLES 3.1 four-attachment blend, depth and scissor draw on the shared model')
    cases.add_argument('--public-gles31-four-attachments-independent-blend-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-four-attachments-independent-blend-draw',
                       help='submit a four-color-attachment independent indexed blend draw through default GLES 3.1')
    cases.add_argument('--public-gles31-four-attachments-independent-blend-draw', action='store_true',
                       help='replay a public GLES 3.1 four-attachment independent indexed blend draw on the shared model')
    cases.add_argument('--public-gles31-four-attachments-independent-blend-depth-stencil-draw-preflight',
                       dest='gles_preflight',
                       action='store_const',
                       const='--gles31-four-attachments-independent-blend-depth-stencil-draw',
                       help='submit a four-color-attachment independent indexed blend, depth and stencil draw through default GLES 3.1')
    cases.add_argument('--public-gles31-four-attachments-independent-blend-depth-stencil-draw',
                       action='store_true',
                       help='replay a public GLES 3.1 four-attachment independent indexed blend, depth and stencil draw on the shared model')
    cases.add_argument('--public-gles31-clip-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-clip-draw',
                       help='submit a near/far clip draw through default GLES 3.1')
    cases.add_argument('--public-gles31-clip-draw', action='store_true',
                       help='replay a public GLES 3.1 near/far clip draw on the shared model')
    cases.add_argument('--public-gles31-viewport-scissor-clip-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-viewport-scissor-clip-draw',
                       help='submit a combined viewport/scissor/clip draw through default GLES 3.1')
    cases.add_argument('--public-gles31-viewport-scissor-clip-draw', action='store_true',
                       help='replay a public GLES 3.1 combined viewport/scissor/clip draw on the shared model')
    cases.add_argument('--public-gles31-invalid-viewport-scissor-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-invalid-viewport-scissor-draw',
                       help='submit an invalid viewport/scissor rejection draw through default GLES 3.1')
    cases.add_argument('--public-gles31-invalid-viewport-scissor-draw', action='store_true',
                       help='replay a public GLES 3.1 invalid viewport/scissor rejection draw on the shared model')
    cases.add_argument('--public-gles31-clip-state-combo-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-clip-state-combo-draw',
                       help='submit a clip/viewport/scissor/depth/cull/offset combo draw through default GLES 3.1')
    cases.add_argument('--public-gles31-clip-state-combo-draw', action='store_true',
                       help='replay a public GLES 3.1 clip/viewport/scissor/depth/cull/offset combo draw on the shared model')
    cases.add_argument('--public-gles31-line-clip-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-line-clip-draw',
                       help='submit a near/far line-clip draw through default GLES 3.1')
    cases.add_argument('--public-gles31-line-clip-draw', action='store_true',
                       help='replay a public GLES 3.1 near/far line-clip draw on the shared model')
    cases.add_argument('--public-gles31-clip-boundary-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-clip-boundary-draw',
                       help='submit a near/far clip-boundary draw through default GLES 3.1')
    cases.add_argument('--public-gles31-clip-boundary-draw', action='store_true',
                       help='replay a public GLES 3.1 near/far clip-boundary draw on the shared model')
    cases.add_argument('--public-gles31-line-clip-varying-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-line-clip-varying-draw',
                       help='submit a near/far line-clip varying draw through default GLES 3.1')
    cases.add_argument('--public-gles31-line-clip-varying-draw', action='store_true',
                       help='replay a public GLES 3.1 near/far line-clip varying draw on the shared model')
    cases.add_argument('--public-gles31-invalid-clip-state-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-invalid-clip-state-draw',
                       help='submit an invalid clip-state rejection draw through default GLES 3.1')
    cases.add_argument('--public-gles31-invalid-clip-state-draw', action='store_true',
                       help='replay a public GLES 3.1 invalid clip-state rejection draw on the shared model')
    cases.add_argument('--public-gles31-side-clip-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-side-clip-draw',
                       help='submit a side-plane clip draw through default GLES 3.1')
    cases.add_argument('--public-gles31-side-clip-draw', action='store_true',
                       help='replay a public GLES 3.1 side-plane clip draw on the shared model')
    cases.add_argument('--public-gles31-point-clip-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-point-clip-draw',
                       help='submit a near/far point-clip draw through default GLES 3.1')
    cases.add_argument('--public-gles31-point-clip-draw', action='store_true',
                       help='replay a public GLES 3.1 near/far point-clip draw on the shared model')
    cases.add_argument('--public-gles31-perspective-clip-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-perspective-clip-draw',
                       help='submit a homogeneous-w clip draw through default GLES 3.1')
    cases.add_argument('--public-gles31-perspective-clip-draw', action='store_true',
                       help='replay a public GLES 3.1 homogeneous-w clip draw on the shared model')
    cases.add_argument('--public-gles31-perspective-extreme-varying-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-perspective-extreme-varying-draw',
                       help='submit an extreme homogeneous-w varying clip draw through default GLES 3.1')
    cases.add_argument('--public-gles31-perspective-extreme-varying-draw', action='store_true',
                       help='replay a public GLES 3.1 extreme homogeneous-w varying clip draw on the shared model')
    cases.add_argument('--public-gles31-perspective-extreme-clip-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-perspective-extreme-clip-draw',
                       help='submit an extreme homogeneous-w clip draw through default GLES 3.1')
    cases.add_argument('--public-gles31-perspective-extreme-clip-draw', action='store_true',
                       help='replay a public GLES 3.1 extreme homogeneous-w clip draw on the shared model')
    cases.add_argument('--public-gles31-clip-varying-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-clip-varying-draw',
                       help='submit a near/far clip draw with smooth varyings through default GLES 3.1')
    cases.add_argument('--public-gles31-clip-varying-draw', action='store_true',
                       help='replay a public GLES 3.1 near/far clip draw with smooth varyings on the shared model')
    cases.add_argument('--public-gles31-scissor-clear-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-scissor-clear-draw',
                       help='submit a scissored color clear draw through default GLES 3.1')
    cases.add_argument('--public-gles31-scissor-clear-draw', action='store_true',
                       help='replay a public GLES 3.1 scissored color clear draw on the shared model')
    cases.add_argument('--public-gles31-scissor-clear-empty-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-scissor-clear-empty-draw',
                       help='submit an empty-scissor color clear draw through default GLES 3.1')
    cases.add_argument('--public-gles31-scissor-clear-empty-draw', action='store_true',
                       help='replay a public GLES 3.1 empty-scissor color clear draw on the shared model')
    cases.add_argument('--public-gles31-scissor-outside-clear-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-scissor-outside-clear-draw',
                       help='submit an outside-scissor color clear draw through default GLES 3.1')
    cases.add_argument('--public-gles31-scissor-outside-clear-draw', action='store_true',
                       help='replay a public GLES 3.1 outside-scissor color clear draw on the shared model')
    cases.add_argument('--public-gles31-cull-front-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-cull-front-draw',
                       help='submit a front-face cull draw through default GLES 3.1')
    cases.add_argument('--public-gles31-cull-front-draw', action='store_true',
                       help='replay a public GLES 3.1 front-face cull draw on the shared model')
    cases.add_argument('--public-gles31-cull-front-cw-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-cull-front-cw-draw',
                       help='submit a CW front-face cull draw through default GLES 3.1')
    cases.add_argument('--public-gles31-cull-front-cw-draw', action='store_true',
                       help='replay a public GLES 3.1 CW front-face cull draw on the shared model')
    cases.add_argument('--public-gles31-invalid-cull-state-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-invalid-cull-state-draw',
                       help='submit an invalid cull state rejection draw through default GLES 3.1')
    cases.add_argument('--public-gles31-invalid-cull-state-draw', action='store_true',
                       help='replay a public GLES 3.1 invalid cull state rejection draw on the shared model')
    cases.add_argument('--public-gles31-flat-varying-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-flat-varying-draw',
                       help='submit a flat-varying draw through default GLES 3.1')
    cases.add_argument('--public-gles31-flat-varying-draw', action='store_true',
                       help='replay a public GLES 3.1 flat-varying draw on the shared model')
    cases.add_argument('--public-gles31-flat-multi-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-flat-multi-draw',
                       help='submit a multi-primitive flat-varying draw through default GLES 3.1')
    cases.add_argument('--public-gles31-flat-multi-draw', action='store_true',
                       help='replay a public GLES 3.1 multi-primitive flat-varying draw on the shared model')
    cases.add_argument('--public-gles31-flat-clip-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-flat-clip-draw',
                       help='submit a near/far clipped flat-varying draw through default GLES 3.1')
    cases.add_argument('--public-gles31-flat-clip-draw', action='store_true',
                       help='replay a public GLES 3.1 near/far clipped flat-varying draw on the shared model')
    cases.add_argument('--public-gles31-cull-back-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-cull-back-draw',
                       help='submit a default back-face cull draw through default GLES 3.1')
    cases.add_argument('--public-gles31-cull-back-draw', action='store_true',
                       help='replay a public GLES 3.1 default back-face cull draw on the shared model')
    cases.add_argument('--public-gles31-cull-front-back-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-cull-front-back-draw',
                       help='submit a front-and-back face cull draw through default GLES 3.1')
    cases.add_argument('--public-gles31-cull-front-back-draw', action='store_true',
                       help='replay a public GLES 3.1 front-and-back face cull draw on the shared model')
    cases.add_argument('--public-gles31-triangle-fan-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-triangle-fan-draw',
                       help='submit a triangle-fan draw through default GLES 3.1')
    cases.add_argument('--public-gles31-triangle-fan-draw', action='store_true',
                       help='replay a public GLES 3.1 triangle-fan draw on the shared model')
    cases.add_argument('--public-gles31-offset-attribute-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-offset-attribute-draw',
                       help='submit an offset-attribute draw through default GLES 3.1')
    cases.add_argument('--public-gles31-offset-attribute-draw', action='store_true',
                       help='replay a public GLES 3.1 offset-attribute draw on the shared model')
    cases.add_argument('--public-gles31-triangle-strip-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-triangle-strip-draw',
                       help='submit a triangle-strip draw through default GLES 3.1')
    cases.add_argument('--public-gles31-triangle-strip-draw', action='store_true',
                       help='replay a public GLES 3.1 triangle-strip draw on the shared model')
    cases.add_argument('--public-gles31-line-loop-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-line-loop-draw',
                       help='submit a line-loop draw through default GLES 3.1')
    cases.add_argument('--public-gles31-line-loop-draw', action='store_true',
                       help='replay a public GLES 3.1 line-loop draw on the shared model')
    cases.add_argument('--public-gles31-line-strip-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-line-strip-draw',
                       help='submit a line-strip draw through default GLES 3.1')
    cases.add_argument('--public-gles31-line-strip-draw', action='store_true',
                       help='replay a public GLES 3.1 line-strip draw on the shared model')
    cases.add_argument('--public-gles31-first-vertex-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles31-first-vertex-draw',
                       help='submit a first-vertex draw through default GLES 3.1')
    cases.add_argument('--public-gles31-first-vertex-draw', action='store_true',
                       help='replay a public GLES 3.1 first-vertex draw on the shared model')
    cases.add_argument('--public-gles31-geometry-draw', action='store_true',
                       help='replay a public GLES 3.1 geometry draw on the shared model')
    cases.add_argument('--public-gles32-diagnostics-preflight', dest='gles_preflight',
                       action='store_const', const='--gles32-diagnostics',
                       help='check debug objects, bounded getters, robust contexts and reset delivery with one Mesa build')
    cases.add_argument('--public-gles32-resource-bounds-preflight', dest='gles_preflight',
                       action='store_const', const='--gles32-resource-bounds',
                       help='require robust context creation from combined discovery')
    cases.add_argument('--public-gl-visibility-preflight', dest='gles_preflight',
                       action='store_const', const='--visibility-preflight',
                       help='check desktop GL bounded readback and visibility queries')
    cases.add_argument('--public-gles32-robust-api-preflight', dest='gles_preflight',
                       action='store_const', const='--gles32-robust-api',
                       help='check bounded GLES 3.2 readback, reset notification and lost-context polling')
    cases.add_argument('--public-gles32-geometry-draw-preflight', dest='gles_preflight',
                       action='store_const', const='--gles32-geometry-draw',
                       help='submit a geometry draw through default GLES 3.2')
    for mode in GLES32_UNIFORM_DRAWS:
        cases.add_argument('--public-' + mode[2:] + '-preflight', dest='gles_preflight',
                           action='store_const', const=mode,
                           help='submit the first GLES 3.2 patch for this joint uniform layout')
    for mode, help_text in GLES32_JOINT_DRAWS.items():
        cases.add_argument('--public-' + mode[2:], dest='gles_resource_draw',
                           action='store_const', const=mode, help=help_text)
    cases.add_argument('--public-gles32-geometry-draw', action='store_true',
                       help='replay a public GLES 3.2 geometry draw on the shared model')
    cases.add_argument('--gpu-indirect-draw', choices=('arrays', 'elements'), action='append',
                       help='produce and consume the original indirect draw buffer on one DUT')
    parser.add_argument('--public-gl-indirect', action='store_true',
                        help='consume GPU-written arguments through the default OpenGL entry points')
    parser.add_argument('--timeout', type=int, default=1080)
    parser.add_argument('--resource-bounds', action='store_true',
                        help='use the combined GSS7/GJP6 resource model for gather, standalone GLES compute, GLES 3.2 geometry or fragment resources, robustness and limits preflight')
    peers = parser.add_mutually_exclusive_group()
    peers.add_argument('--shared-reset-peer', dest='reset_peer', action='store_const', const='--shared-reset-peer',
                       help='share the patch program with the idle context during a live reset')
    peers.add_argument('--implicit-fragment-program', dest='reset_peer', action='store_const',
                       const='--implicit-fragment-program',
                       help='match two implicit varyings declared in opposite orders across separate programs')
    peers.add_argument('--mixed-fragment-program', dest='reset_peer', action='store_const',
                       const='--mixed-fragment-program',
                       help='check implicit varying allocation around a reserved explicit slot')
    for shape in ('array', 'matrix', 'matrix-array', 'struct'):
        option = f'--{shape}-fragment-program'
        peers.add_argument(option, dest='reset_peer', action='store_const', const=option,
                           help=f'pass a geometry {shape} to a separate fragment program across vertex fault and retry')
    peers.add_argument('--varying-fragment-program', dest='reset_peer', action='store_const', const='--varying-fragment-program',
                       help='link explicit geometry outputs to a separate fragment program on vertex fault and retry')
    peers.add_argument('--separate-fragment-program', dest='reset_peer', action='store_const', const='--separate-fragment-program',
                       help='split the fragment program from the other patch stages and check error attribution')
    peers.add_argument('--queued-reset-peer', dest='reset_peer', action='store_const', const='--queued-reset-peer',
                       help='share the program and read the queued patch error after relabeling')
    peers.add_argument('--glthread-reset-peer', dest='reset_peer', action='store_const', const='--glthread-reset-peer',
                       help='submit the patch on the GLThread worker with a shared idle context')
    peers.add_argument('--concurrent-reset-peer', dest='reset_peer', action='store_const',
                       const='--concurrent-reset-peer',
                       help='poll a shared peer on a second client thread before the patch worker returns')
    parser.add_argument('--hold-patch-fetch', choices=('vs', 'tcs', 'tes', 'gs', 'fs'),
                        help='hold a shader entry response instead of the patch descriptor during reset')
    args = parser.parse_args()
    peer_modes = ['--gles32-reset-draw', '--gles32-timeout-draw', '--gles32-scheduler-timeout-draw']
    if args.hold_patch_fetch and args.gles_resource_draw not in peer_modes:
        parser.error('--hold-patch-fetch requires a GLES 3.2 patch cancellation or timeout')
    if args.reset_peer in ('--mixed-fragment-program', '--struct-fragment-program',
                           '--matrix-array-fragment-program', '--implicit-fragment-program',
                           '--varying-fragment-program', '--array-fragment-program', '--matrix-fragment-program'):
        peer_modes = ['--gles32-vertex-fault-draw']
    elif args.reset_peer == '--separate-fragment-program':
        peer_modes.append('--gles32-vertex-fault-draw')
    if args.reset_peer and args.gles_resource_draw not in peer_modes:
        parser.error(f'{args.reset_peer} requires one of {peer_modes}')
    if (args.gles_preflight or args.public_gles_compute or args.gles_resource_draw) in (
            '--gles31-compute-textures-image-root-recovery', '--gles32-compute-textures-image-root-recovery',
            '--gles31-compute-textures-image-leaf-recovery', '--gles32-compute-textures-image-leaf-recovery',
            '--gles31-compute-textures-image-fetch-recovery', '--gles32-compute-textures-image-fetch-recovery',
            '--gles31-compute-textures-image-gdf-log-recovery', '--gles32-compute-textures-image-gdf-log-recovery',
            '--gles31-compute-textures-image-gdf-recovery', '--gles32-compute-textures-image-gdf-recovery',
            '--gles31-compute-textures-image-log-recovery', '--gles32-compute-textures-image-log-recovery',
            '--gles31-compute-textures-image-recovery', '--gles32-compute-textures-image-recovery',
            *(f'--gles{version}-compute-textures{suffix}' for version in (31, 32) for suffix in ENTRY_WATCHDOGS),
            '--gles31-compute-textures-image-write-watchdog', '--gles32-compute-textures-image-write-watchdog',
            '--gles31-compute-textures-image-watchdog', '--gles32-compute-textures-image-watchdog',
            '--gles31-compute-textures-image-read-fault', '--gles32-compute-textures-image-read-fault',
            '--gles31-compute-textures-image-debug', '--gles32-compute-textures-image-debug',
            *(f'--gles{version}-compute-textures{suffix}' for version in (31, 32) for suffix in IMAGE_GROUPS),
            '--gles31-compute-textures-image-atomics', '--gles32-compute-textures-image-atomics',
            '--gles31-compute-textures-image-contention', '--gles32-compute-textures-image-contention',
            '--gles31-compute-textures-image-bounds-cube-mip', '--gles32-compute-textures-image-bounds-cube-mip',
            '--gles31-compute-textures-image-bounds-cube-mip-plane', '--gles32-compute-textures-image-bounds-cube-mip-plane',
            '--gles31-compute-textures-image-bounds-cube', '--gles32-compute-textures-image-bounds-cube',
            '--gles31-compute-textures-image-bounds-array-mip-plane', '--gles32-compute-textures-image-bounds-array-mip-plane',
            '--gles31-compute-textures-image-bounds-array-mip', '--gles32-compute-textures-image-bounds-array-mip',
            '--gles31-compute-textures-image-bounds-array', '--gles32-compute-textures-image-bounds-array',
            '--gles31-compute-textures-image-bounds-3d-mip-plane', '--gles32-compute-textures-image-bounds-3d-mip-plane',
            '--gles31-compute-textures-image-bounds-3d-mip', '--gles32-compute-textures-image-bounds-3d-mip',
            '--gles31-compute-textures-image-bounds-3d', '--gles32-compute-textures-image-bounds-3d',
            '--gles31-compute-textures-image-bounds-y-mip2', '--gles32-compute-textures-image-bounds-y-mip2',
            '--gles31-compute-textures-image-bounds-y', '--gles32-compute-textures-image-bounds-y',
            '--gles31-compute-textures-image-bounds', '--gles32-compute-textures-image-bounds',
            '--gles31-compute-textures-bounded-indirect-recovery', '--gles32-compute-textures-bounded-indirect-recovery',
            '--gles31-compute-textures-bounded-indirect-fault', '--gles32-compute-textures-bounded-indirect-fault',
            '--gles31-compute-textures-bounded', '--gles31-compute-textures-bounded-indirect',
            '--gles31-compute-textures-bounded-counter', '--gles31-compute-textures-bounded-storage',
            '--gles32-robust-combined-stores', '--gles31-combined-stores', '--gles31-combined-outputs', '--gles31-bounded-textures', '--gles32-robust-fragment-buffers', '--gles32-robust-fragment-images',
            '--gles32-robust-image-layers', '--gles32-robust-image-cube', '--gles32-robust-image-depth', '--gles32-robust-image-atomics',
            '--gles32-robust-image-signed-atomics', '--gles32-robust-image-float-exchange', '--gles32-resource-bounds', '--gles32-diagnostics',
            *GLES32_EXTENSION_DRAWS,
            '--gles32-fragment-ubo-fault-draw', '--gles32-fragment-fetch-fault-draw', '--gles32-scheduler-timeout-draw', '--gles32-vertex-fault-draw', '--gles32-ubo-fault-draw', *GLES32_SELECTOR_FAULTS, *GLES32_PATCH_FETCHES, *GLES32_UNIFORM_DRAWS):
        args.resource_bounds = True
    elif args.resource_bounds and not (
            args.case or args.gles_resource_draw in GLES32_JOINT_DRAWS or args.public_gles32_geometry_draw or
            args.gles_preflight in ('--visibility-preflight', '--gles32-robust-api', '--gles31-resource-limits',
                                    '--gles31-stage-interfaces',
                                    '--gles31-runtime-gather', '--gles31-cube-array-texture-fetch',
                                    '--gles31-four-attachments-independent-blend-draw') or
            (args.gles_preflight or args.gles_resource_draw) in ('--gles31-fragment-images', '--gles31-fragment-buffers') or
            (args.public_gles_compute and args.public_gles_compute != '--gles31-compute-textures-flow')):
        parser.error('--resource-bounds requires --case, standalone GLES compute, GLES 3.2 geometry, '
                     'or a supported fragment resource, extension, robustness or limits check')
    cases = ([] if (args.public_gles_vertex_feedback or args.public_gl_visibility_sync or args.public_gles_ordered_dither or
                    args.public_gles_typed_mrt or args.gallium_typed_rgb or args.gallium_integer_arithmetic) else
             ['indirect-draw-args'] if args.indirect_draw_args else
             [FP32_CASE] if args.fp32 else
             [FP32_EDGES_CASE] if args.fp32_edges else
             [HALF_PACKING_CASE] if args.half_packing else
             list(NORMALIZED_PACKING_FORMATS) if args.normalized_packing else
             (args.integer_bitfields or list(BITFIELD_CASES)) if args.integer_bitfields is not None else
             [CARRY_BORROW_CASE] if args.carry_borrow else
             [INTEGER_MINMAX_CASE] if args.integer_minmax else
             [INTEGER_ABS_SIGN_CASE] if args.integer_abs_sign else
             args.case or ([] if (args.gallium_resolve or args.gallium_resolve_preflight or
                                  args.rendered_attachment or args.gpu_indirect_draw or args.gles_preflight or
                                  args.public_gles31_textures or args.public_gles_compute or
                                  args.public_gles31_multisample_texture_fetch or
                                  args.public_gles31_cube_texture_fetch or
                                  args.public_gles31_cube_array_texture_fetch or
                                  args.public_gles31_scissor_draw or
                                  args.public_gles31_scissor_clamp_draw or
                                  args.public_gles31_scissor_empty_draw or
                                  args.public_gles31_scissor_outside_draw or
                                  args.public_gles31_scissor_negative_origin_draw or
                                  args.public_gles31_scissor_outside_clear_draw or
                                  args.public_gles31_geometry_draw or
                                  args.public_gles32_geometry_draw or
                                  args.public_gles31_viewport_draw or
                                  args.public_gles31_viewport_negative_draw or
                                  args.public_gles31_viewport_boundary_draw or
                                  args.public_gles31_viewport_min_origin_draw or
                                  args.public_gles31_viewport_clamp_draw or
                                  args.public_gles31_line_draw or
                                  args.public_gles31_line_endpoint_precision_draw or
                                  args.public_gles31_point_draw or
                                  args.public_gles31_point_subpixel_boundary_draw or
                                  args.public_gles31_point_size_clamp_draw or
                                  args.public_gles31_nan_point_size_draw or
                                  args.public_gles31_zero_point_size_draw or
                                  args.public_gles31_point_max_draw or
                                  args.public_gles31_point_sizes_draw or
                                  args.public_gles31_wide_line_draw or
                                  args.public_gles31_invalid_line_width_draw or
                                  args.public_gles31_wide_line_max_draw or
                                  args.public_gles31_polygon_offset_draw or
                                  args.public_gles31_polygon_offset_equal_draw or
                                  args.public_gles31_polygon_offset_subunit_draw or
                                  args.public_gles31_polygon_offset_factor_draw or
                                  args.public_gles31_polygon_offset_units_draw or args.public_gles31_polygon_offset_stencil_only_bypass_draw or args.public_gles31_d32f_polygon_offset_draw or args.public_gles31_polygon_offset_point_bypass_draw or args.public_gles31_polygon_offset_line_bypass_draw or args.public_gles31_polygon_offset_no_depth_bypass_draw or args.public_gles31_polygon_offset_frag_depth_bypass_draw or
                              args.public_gles31_polygon_offset_positive_draw or
                              args.public_gles31_polygon_offset_slope_draw or
                                  args.public_gles31_facing_cull_draw or
                                  args.public_gles31_base_vertex_draw or
                                  args.public_gles31_restart_draw or
                                  args.public_gles31_ubyte_restart_draw or
                                  args.public_gles31_ubyte_restart_offset_draw or
                                  args.public_gles31_instanced_restart_draw or
                                  args.public_gles31_uint_restart_draw or
                              args.public_gles31_uint_restart_offset_draw or
                                  args.public_gles31_instanced_draw or
                                  args.public_gles31_first_vertex_instanced_draw or
                              args.public_gles31_indexed_instanced_draw or
                              args.public_gles31_combined_input_draw or
                                  args.public_gles31_divisor_draw or
                                  args.public_gles31_depth_range_draw or
                              args.public_gles31_depth_range_reversed_draw or
                                  args.public_gles31_depth_range_reversed_draw or
                                  args.public_gles31_depth_range_clamp_draw or
                                  args.public_gles31_vec3_attribute_draw or
                                  args.public_gles31_triangle_fan_draw or
                                  args.public_gles31_offset_attribute_draw or
                                  args.public_gles31_triangle_strip_draw or
                                  args.public_gles31_line_loop_draw or
                                  args.public_gles31_line_strip_draw or
                                  args.public_gles31_first_vertex_draw or
                                  args.public_gles31_vec2_attribute_draw or
                                  args.public_gles31_uint_index_draw or
                                  args.public_gles31_ubyte_index_draw or
                                  args.public_gles31_invalid_index_draw or
                                  args.public_gles31_invalid_instanced_draw or
                                  args.public_gles31_normalized_attribute_draw or
                                  args.public_gles31_offset_normalized_draw or
                                  args.public_gles31_normalized_divisor_draw or
                                  args.public_gles31_mixed_attributes_divisor_draw or
                                  args.public_gles31_offset_normalized_divisor_draw or
                                  args.public_gles31_divisor2_draw or
                                  args.public_gles31_s8_normalized_draw or
                                  args.public_gles31_f16_draw or
                                  args.public_gles31_s8_raw_draw or
                                  args.public_gles31_u8_raw_draw or
                                  args.public_gles31_unorm16_draw or
                                  args.public_gles31_snorm16_draw or
                                  args.public_gles31_s16_raw_draw or
                                  args.public_gles31_u16_raw_draw or
                                  args.public_gles31_u32_raw_draw or
                                  args.public_gles31_s32_raw_draw or
                                  args.public_gles31_unorm32_draw or
                                  args.public_gles31_snorm32_draw or
                                  args.public_gles31_unorm2101010_draw or
                                  args.public_gles31_uint2101010_draw or
                                  args.public_gles31_fixed16_draw or
                                  args.public_gles31_mediump_draw or
                                  args.public_gles31_edge_tie_draw or
                                  args.public_gles31_fragcoord_draw or
                                  args.public_gles31_discard_draw or
                                  args.public_gles31_pointcoord_draw or
                                  args.public_gles31_index_offset_draw or
                              args.public_gles31_uint_index_offset_draw or
                              args.public_gles31_indexed_strip_offset_draw or
                                  args.public_gles31_lowp_draw or
                                  args.public_gles31_depth_greater_draw or
                                  args.public_gles31_invalid_depth_state_draw or
                                  args.public_gles31_frontfacing_draw or
                                  args.public_gles31_s32_pure_draw or
                                  args.public_gles31_u32_pure_draw or
                                  args.public_gles31_u16_pure_draw or
                                  args.public_gles31_s16_pure_draw or
                                  args.public_gles31_u8_pure_draw or
                                  args.public_gles31_s8_pure_draw or
                                  args.public_gles31_depth_always_draw or
                                  args.public_gles31_depth_never_draw or
                                  args.public_gles31_depth_notequal_draw or
                                  args.public_gles31_depth_gequal_draw or
                                  args.public_gles31_depth_lequal_draw or
                                  args.public_gles31_depth_equal_draw or
                              args.public_gles31_depth_write_mask_draw or
                              args.public_gles31_d24_depth_quantization_draw or
                              args.public_gles31_color_mask_draw or
                              args.public_gles31_color_mask_zero_draw or
                              args.public_gles31_blend_minmax_draw or
                              args.public_gles31_blend_dst_color_draw or
                              args.public_gles31_blend_src_color_draw or
                              args.public_gles31_blend_inv_src_color_draw or
                              args.public_gles31_blend_dst_alpha_draw or
                              args.public_gles31_blend_inv_dst_alpha_draw or
                              args.public_gles31_blend_src_alpha_fract_draw or
                              args.public_gles31_blend_alpha_subtract_draw or
                              args.public_gles31_blend_reverse_subtract_draw or
                              args.public_gles31_blend_reverse_alpha_draw or
                              args.public_gles31_blend_inv_dst_color_draw or
                              args.public_gles31_blend_src_alpha_saturate_draw or
                              args.public_gles31_blend_cull_draw or
                              args.public_gles31_blend_depth_stencil_draw or
                              args.public_gles31_blend_alpha_draw or
                              args.public_gles31_invalid_vertex_binding_draw or
                              args.public_gles31_invalid_attribute_binding_draw or
                              args.public_gles31_invalid_attribute_state_draw or
                              args.public_gles31_additive_blend_draw or
                              args.public_gles31_blend_separate_draw or
                              args.public_gles31_blend_constant_draw or
                              args.public_gles31_blend_color_clamp_draw or
                              args.public_gles31_blend_constant_alpha_draw or
                              args.public_gles31_blend_inv_constant_color_draw or
                              args.public_gles31_blend_inv_constant_alpha_draw or
                              args.public_gles31_blend_mask_draw or
                              args.public_gles31_blend_subtract_draw or
                              args.public_gles31_blend_depth_draw or
                              args.public_gles31_blend_depth_scissor_draw or
                              args.public_gles31_stencil_test_draw or
                              args.public_gles31_stencil_always_draw or
                              args.public_gles31_stencil_scissor_draw or
                              args.public_gles31_stencil_lequal_draw or
                              args.public_gles31_stencil_gequal_draw or
                              args.public_gles31_stencil_greater_draw or
                              args.public_gles31_stencil_less_draw or
                              args.public_gles31_stencil_notequal_draw or
                              args.public_gles31_invalid_stencil_state_draw or
                              args.public_gles31_stencil_two_sided_draw or
                              args.public_gles31_stencil_ops_wrap_draw or
                              args.public_gles31_blend_stencil_draw or
                              args.public_gles31_depth_stencil_combo_draw or
                              args.public_gles31_depth_stencil_scissor_draw or
                              args.public_gles31_invalid_blend_state_draw or
                              args.public_gles31_four_attachments_draw or
                              args.public_gles31_four_attachments_scissor_draw or args.public_gles31_four_attachments_blend_depth_draw or args.public_gles31_four_attachments_blend_depth_stencil_draw or args.public_gles31_four_attachments_blend_depth_scissor_draw or args.public_gles31_four_attachments_independent_blend_draw or args.public_gles31_four_attachments_independent_blend_depth_stencil_draw or
                                  args.public_gles31_cull_front_back_draw or
                                  args.public_gles31_uniform_block_draw or
                                  args.public_gles31_vertex_uniform_block_draw or
                                  args.public_gles31_ubo_alias_limit_draw or
                                  args.gles_resource_draw is not None or
                                  args.public_gles31_full_resource_combo_draw)
                           else [CHECKED_GATHER_CASE]))
    rendered = args.rendered_attachment or []
    resolves = list(GALLIUM_RESOLVE_CASES) if args.gallium_resolve_preflight else args.gallium_resolve or []
    require(len(resolves) == len(set(resolves)), 'a resolve batch cannot repeat a case')
    arithmetic = args.gallium_integer_arithmetic or []
    if len(arithmetic) != len(set(arithmetic)):
        parser.error('an integer arithmetic batch cannot repeat a case')
    indirect = args.gpu_indirect_draw or []
    if args.public_gl_indirect and not indirect:
        parser.error('--public-gl-indirect requires --gpu-indirect-draw')
    require(len(cases) == len(set(cases)) and len(rendered) == len(set(rendered)), 'a replay batch cannot repeat a case')
    require(len(indirect) == len(set(indirect)), 'an indirect draw batch cannot repeat a layout')
    require(0 < args.timeout <= 604800, 'timeout must be 1..604800 seconds')
    gpu = next(path for path in (ROOT, *ROOT.parents) if (path / '.git').is_dir())
    dut = args.dut.resolve(strict=True)
    require(dut.is_relative_to(gpu / '.artifacts'), 'shared model must be inside the GPU artifacts directory')
    image = subprocess.check_output(['docker', 'image', 'inspect', args.compiler_image, '--format', '{{.Id}}'],
                                    text=True).strip()
    require(image.startswith('sha256:') and len(image) == 71, 'compiler image must have a local immutable ID')
    require(not subprocess.check_output(['git', 'status', '--porcelain'], cwd=ROOT).strip(),
            'commit the original compute producer before shared replay')
    directory = Path(tempfile.mkdtemp(prefix='cg', dir=gpu / '.artifacts'))
    preserve = False
    try:
        source = directory / 'source'
        source.mkdir()
        with subprocess.Popen(['git', 'archive', 'HEAD'], cwd=ROOT, stdout=subprocess.PIPE) as archive:
            try:
                subprocess.run(['tar', '-x', '-C', source], stdin=archive.stdout, check=True)
            finally:
                archive.stdout.close()
            require(archive.wait() == 0, 'could not archive checked compute source')
        with regular(dut / 'verilator' / VERILATOR_LOCK).open('rb') as lock:
            fcntl.flock(lock, fcntl.LOCK_SH | fcntl.LOCK_NB)
            if args.public_gles_typed_mrt or args.public_gl_visibility_sync or args.public_gles_vertex_feedback:
                groups = args.public_gles_typed_mrt or ()
                require(len(groups) == len(set(groups)), 'a typed MRT batch cannot repeat a group')
                require(0 < args.timeout <= 86400, 'sample replay timeout must be 1..86400 seconds')
                _, identities, _, _ = verilator_qualification(dut / 'verilator', dut / 'rtl')
                mode = ('--vertex-feedback-live' if args.public_gles_vertex_feedback else
                        '--attachmentless-live' if args.public_gl_visibility_sync else '--gles-typed-mrt')
                return replay_public_gles(gpu, source, directory, image, args.timeout, identities,
                                          mode, dut, None, mrt_groups=groups)
            if resolves or args.gallium_typed_rgb or arithmetic:
                return replay_gallium_framebuffer(gpu, source, directory, dut, image, args.timeout, resolves,
                                                  preflight=args.gallium_resolve_preflight,
                                                  rgb=args.gallium_typed_rgb, arithmetic=arithmetic)
            if args.public_gles_ordered_dither:
                require(0 < args.timeout <= 86400, 'sample replay timeout must be 1..86400 seconds')
                _, identities, _, _ = verilator_qualification(dut / 'verilator', dut / 'rtl', ordered_dither=True)
                return replay_public_gles(gpu, source, directory, image, args.timeout, identities,
                                          '--multisample-dither-gles', dut, None)
            replay(gpu, source, directory, dut, image, args.timeout, cases, resource_bounds=args.resource_bounds,
                   rendered_samples=rendered, indirect_layouts=indirect, public_gl_indirect=args.public_gl_indirect,
                   reset_peer=args.reset_peer, hold_patch_fetch=args.hold_patch_fetch,
                   gles_preflight=args.gles_preflight, gles_resource_draw=args.gles_resource_draw,
                   gles_live=(args.public_gles31_textures or args.public_gles31_sampler_array or
                              args.public_gles31_runtime_gather or args.public_gles31_multisample_texture_fetch or
                              args.public_gles31_cube_texture_fetch or
                              args.public_gles31_cube_array_texture_fetch or
                              args.public_gles31_scissor_draw or
                              args.public_gles31_scissor_clamp_draw or
                              args.public_gles31_scissor_empty_draw or
                              args.public_gles31_scissor_outside_draw or
                              args.public_gles31_scissor_negative_origin_draw or
                              args.public_gles31_geometry_draw or
                              args.public_gles32_geometry_draw or
                              args.public_gles31_viewport_draw or
                              args.public_gles31_viewport_negative_draw or
                              args.public_gles31_viewport_boundary_draw or
                              args.public_gles31_viewport_min_origin_draw or
                              args.public_gles31_viewport_clamp_draw or
                              args.public_gles31_line_draw or
                              args.public_gles31_line_endpoint_precision_draw or
                              args.public_gles31_point_draw or
                              args.public_gles31_point_subpixel_boundary_draw or
                              args.public_gles31_point_size_clamp_draw or
                              args.public_gles31_nan_point_size_draw or
                              args.public_gles31_zero_point_size_draw or
                              args.public_gles31_point_max_draw or
                              args.public_gles31_point_sizes_draw or
                              args.public_gles31_wide_line_draw or
                              args.public_gles31_invalid_line_width_draw or
                              args.public_gles31_wide_line_max_draw or
                              args.public_gles31_polygon_offset_draw or
                              args.public_gles31_polygon_offset_equal_draw or
                              args.public_gles31_polygon_offset_subunit_draw or
                              args.public_gles31_polygon_offset_factor_draw or
                              args.public_gles31_polygon_offset_units_draw or args.public_gles31_polygon_offset_stencil_only_bypass_draw or args.public_gles31_d32f_polygon_offset_draw or args.public_gles31_polygon_offset_point_bypass_draw or args.public_gles31_polygon_offset_line_bypass_draw or args.public_gles31_polygon_offset_no_depth_bypass_draw or args.public_gles31_polygon_offset_frag_depth_bypass_draw or
                              args.public_gles31_polygon_offset_positive_draw or
                              args.public_gles31_polygon_offset_slope_draw or
                              args.public_gles31_facing_cull_draw or
                              args.public_gles31_base_vertex_draw or
                              args.public_gles31_restart_draw or
                              args.public_gles31_ubyte_restart_draw or
                              args.public_gles31_ubyte_restart_offset_draw or
                              args.public_gles31_instanced_restart_draw or
                              args.public_gles31_uint_restart_draw or
                              args.public_gles31_uint_restart_offset_draw or
                              args.public_gles31_instanced_draw or
                              args.public_gles31_first_vertex_instanced_draw or
                              args.public_gles31_indexed_instanced_draw or
                              args.public_gles31_combined_input_draw or
                              args.public_gles31_divisor_draw or
                              args.public_gles31_depth_range_draw or
                              args.public_gles31_depth_range_reversed_draw or
                              args.public_gles31_depth_range_clamp_draw or
                              args.public_gles31_vec3_attribute_draw or
                              args.public_gles31_triangle_fan_draw or
                              args.public_gles31_offset_attribute_draw or
                              args.public_gles31_triangle_strip_draw or
                              args.public_gles31_line_loop_draw or
                              args.public_gles31_line_strip_draw or
                              args.public_gles31_first_vertex_draw or
                              args.public_gles31_vec2_attribute_draw or
                              args.public_gles31_uint_index_draw or
                              args.public_gles31_ubyte_index_draw or
                              args.public_gles31_invalid_index_draw or
                              args.public_gles31_invalid_instanced_draw or
                              args.public_gles31_normalized_attribute_draw or
                              args.public_gles31_offset_normalized_draw or
                              args.public_gles31_normalized_divisor_draw or
                              args.public_gles31_mixed_attributes_divisor_draw or
                              args.public_gles31_offset_normalized_divisor_draw or
                              args.public_gles31_divisor2_draw or
                              args.public_gles31_s8_normalized_draw or
                              args.public_gles31_f16_draw or
                              args.public_gles31_s8_raw_draw or
                              args.public_gles31_u8_raw_draw or
                              args.public_gles31_unorm16_draw or
                              args.public_gles31_snorm16_draw or
                              args.public_gles31_s16_raw_draw or
                              args.public_gles31_u16_raw_draw or
                              args.public_gles31_u32_raw_draw or
                              args.public_gles31_s32_raw_draw or
                              args.public_gles31_unorm32_draw or
                              args.public_gles31_snorm32_draw or
                              args.public_gles31_unorm2101010_draw or
                              args.public_gles31_uint2101010_draw or
                              args.public_gles31_fixed16_draw or
                              args.public_gles31_mediump_draw or
                              args.public_gles31_edge_tie_draw or
                              args.public_gles31_fragcoord_draw or
                              args.public_gles31_discard_draw or
                              args.public_gles31_pointcoord_draw or
                              args.public_gles31_index_offset_draw or
                              args.public_gles31_uint_index_offset_draw or
                              args.public_gles31_indexed_strip_offset_draw or
                              args.public_gles31_lowp_draw or
                              args.public_gles31_depth_greater_draw or
                              args.public_gles31_invalid_depth_state_draw or
                              args.public_gles31_frontfacing_draw or
                              args.public_gles31_s32_pure_draw or
                              args.public_gles31_u32_pure_draw or
                              args.public_gles31_u16_pure_draw or
                              args.public_gles31_s16_pure_draw or
                              args.public_gles31_u8_pure_draw or
                              args.public_gles31_s8_pure_draw or
                              args.public_gles31_depth_always_draw or
                              args.public_gles31_depth_never_draw or
                              args.public_gles31_depth_notequal_draw or
                              args.public_gles31_depth_gequal_draw or
                              args.public_gles31_depth_lequal_draw or
                              args.public_gles31_depth_equal_draw or
                              args.public_gles31_depth_write_mask_draw or
                              args.public_gles31_d24_depth_quantization_draw or
                              args.public_gles31_color_mask_draw or
                              args.public_gles31_color_mask_zero_draw or
                              args.public_gles31_blend_minmax_draw or
                              args.public_gles31_blend_dst_color_draw or
                              args.public_gles31_blend_src_color_draw or
                              args.public_gles31_blend_inv_src_color_draw or
                              args.public_gles31_blend_dst_alpha_draw or
                              args.public_gles31_blend_inv_dst_alpha_draw or
                              args.public_gles31_blend_src_alpha_fract_draw or
                              args.public_gles31_blend_alpha_subtract_draw or
                              args.public_gles31_blend_reverse_subtract_draw or
                              args.public_gles31_blend_reverse_alpha_draw or
                              args.public_gles31_blend_inv_dst_color_draw or
                              args.public_gles31_blend_src_alpha_saturate_draw or
                              args.public_gles31_blend_cull_draw or
                              args.public_gles31_blend_depth_stencil_draw or
                              args.public_gles31_blend_alpha_draw or
                              args.public_gles31_invalid_vertex_binding_draw or
                              args.public_gles31_invalid_attribute_binding_draw or
                              args.public_gles31_invalid_attribute_state_draw or
                              args.public_gles31_additive_blend_draw or
                              args.public_gles31_blend_separate_draw or
                              args.public_gles31_blend_constant_draw or
                              args.public_gles31_blend_color_clamp_draw or
                              args.public_gles31_blend_constant_alpha_draw or
                              args.public_gles31_blend_inv_constant_color_draw or
                              args.public_gles31_blend_inv_constant_alpha_draw or
                              args.public_gles31_blend_mask_draw or
                              args.public_gles31_blend_subtract_draw or
                              args.public_gles31_blend_depth_draw or
                              args.public_gles31_blend_depth_scissor_draw or
                              args.public_gles31_stencil_test_draw or
                              args.public_gles31_stencil_always_draw or
                              args.public_gles31_stencil_scissor_draw or
                              args.public_gles31_stencil_lequal_draw or
                              args.public_gles31_stencil_gequal_draw or
                              args.public_gles31_stencil_greater_draw or
                              args.public_gles31_stencil_less_draw or
                              args.public_gles31_stencil_notequal_draw or
                              args.public_gles31_invalid_stencil_state_draw or
                              args.public_gles31_stencil_two_sided_draw or
                              args.public_gles31_stencil_ops_wrap_draw or
                              args.public_gles31_blend_stencil_draw or
                              args.public_gles31_depth_stencil_combo_draw or
                              args.public_gles31_depth_stencil_scissor_draw or
                              args.public_gles31_invalid_blend_state_draw or
                              args.public_gles31_four_attachments_draw or
                              args.public_gles31_four_attachments_scissor_draw or args.public_gles31_four_attachments_blend_depth_draw or args.public_gles31_four_attachments_blend_depth_stencil_draw or args.public_gles31_four_attachments_blend_depth_scissor_draw or args.public_gles31_four_attachments_independent_blend_draw or args.public_gles31_four_attachments_independent_blend_depth_stencil_draw or
                              args.public_gles31_clip_draw or
                              args.public_gles31_viewport_scissor_clip_draw or
                              args.public_gles31_invalid_viewport_scissor_draw or
                              args.public_gles31_clip_state_combo_draw or
                              args.public_gles31_line_clip_draw or
                              args.public_gles31_clip_boundary_draw or
                              args.public_gles31_line_clip_varying_draw or
                              args.public_gles31_invalid_clip_state_draw or
                              args.public_gles31_side_clip_draw or
                              args.public_gles31_point_clip_draw or
                              args.public_gles31_perspective_clip_draw or
                              args.public_gles31_perspective_extreme_varying_draw or
                              args.public_gles31_perspective_extreme_clip_draw or
                              args.public_gles31_clip_varying_draw or
                              args.public_gles31_scissor_clear_draw or
                              args.public_gles31_scissor_clear_empty_draw or
                              args.public_gles31_scissor_outside_clear_draw or
                              args.public_gles31_cull_front_draw or
                              args.public_gles31_cull_front_cw_draw or
                              args.public_gles31_invalid_cull_state_draw or
                              args.public_gles31_flat_varying_draw or
                              args.public_gles31_flat_multi_draw or
                              args.public_gles31_flat_clip_draw or
                              args.public_gles31_cull_back_draw or
                              args.public_gles31_cull_front_back_draw or
                              args.public_gles31_uniform_block_draw or
                              args.public_gles31_vertex_uniform_block_draw or
                              args.public_gles31_ubo_alias_limit_draw or
                              args.gles_resource_draw is not None or
                              args.public_gles31_full_resource_combo_draw),
                   gles_compute=args.public_gles_compute,
                   gles_sampler_array=args.public_gles31_sampler_array,
                   gles_runtime_gather=args.public_gles31_runtime_gather,
                   gles_multisample_texture=args.public_gles31_multisample_texture_fetch,
                   gles_cube_texture=args.public_gles31_cube_texture_fetch,
                   gles_cube_array_texture=args.public_gles31_cube_array_texture_fetch,
                   gles_scissor_draw=args.public_gles31_scissor_draw,
                   gles_scissor_clamp_draw=args.public_gles31_scissor_clamp_draw,
                   gles_scissor_empty_draw=args.public_gles31_scissor_empty_draw,
                   gles_scissor_outside_draw=args.public_gles31_scissor_outside_draw,
                   gles_scissor_negative_origin_draw=args.public_gles31_scissor_negative_origin_draw,
                   gles_geometry_draw=args.public_gles31_geometry_draw,
                   gles_es32_geometry_draw=args.public_gles32_geometry_draw,
                   gles_viewport_draw=args.public_gles31_viewport_draw,
                   gles_viewport_negative_draw=args.public_gles31_viewport_negative_draw,
                   gles_viewport_boundary_draw=args.public_gles31_viewport_boundary_draw,
                   gles_viewport_min_origin_draw=args.public_gles31_viewport_min_origin_draw,
                   gles_viewport_clamp_draw=args.public_gles31_viewport_clamp_draw,
                   gles_line_draw=args.public_gles31_line_draw,
                   gles_line_endpoint_precision_draw=args.public_gles31_line_endpoint_precision_draw,
                   gles_point_draw=args.public_gles31_point_draw,
                   gles_point_subpixel_boundary_draw=args.public_gles31_point_subpixel_boundary_draw,
                   gles_point_size_clamp_draw=args.public_gles31_point_size_clamp_draw,
                   gles_nan_point_size_draw=args.public_gles31_nan_point_size_draw,
                   gles_zero_point_size_draw=args.public_gles31_zero_point_size_draw,
                   gles_point_max_draw=args.public_gles31_point_max_draw,
                   gles_point_sizes_draw=args.public_gles31_point_sizes_draw,
                   gles_wide_line_draw=args.public_gles31_wide_line_draw,
                   gles_invalid_line_width_draw=args.public_gles31_invalid_line_width_draw,
                   gles_wide_line_max_draw=args.public_gles31_wide_line_max_draw,
                   gles_polygon_offset_draw=args.public_gles31_polygon_offset_draw,
                   gles_polygon_offset_equal_draw=args.public_gles31_polygon_offset_equal_draw,
                   gles_polygon_offset_subunit_draw=args.public_gles31_polygon_offset_subunit_draw,
                   gles_polygon_offset_factor_draw=args.public_gles31_polygon_offset_factor_draw,
                   gles_polygon_offset_units_draw=args.public_gles31_polygon_offset_units_draw,
                   gles_polygon_offset_stencil_only_bypass_draw=args.public_gles31_polygon_offset_stencil_only_bypass_draw,
                   gles_d32f_polygon_offset_draw=args.public_gles31_d32f_polygon_offset_draw,
                   gles_polygon_offset_point_bypass_draw=args.public_gles31_polygon_offset_point_bypass_draw,
                   gles_polygon_offset_line_bypass_draw=args.public_gles31_polygon_offset_line_bypass_draw,
                   gles_polygon_offset_no_depth_bypass_draw=args.public_gles31_polygon_offset_no_depth_bypass_draw,
                   gles_polygon_offset_frag_depth_bypass_draw=args.public_gles31_polygon_offset_frag_depth_bypass_draw,
                   gles_polygon_offset_positive_draw=args.public_gles31_polygon_offset_positive_draw,
                   gles_polygon_offset_slope_draw=args.public_gles31_polygon_offset_slope_draw,
                   gles_facing_cull_draw=args.public_gles31_facing_cull_draw,
                   gles_base_vertex_draw=args.public_gles31_base_vertex_draw,
                   gles_restart_draw=args.public_gles31_restart_draw,
                   gles_ubyte_restart_draw=args.public_gles31_ubyte_restart_draw,
                   gles_ubyte_restart_offset_draw=args.public_gles31_ubyte_restart_offset_draw,
                   gles_instanced_restart_draw=args.public_gles31_instanced_restart_draw,
                   gles_uint_restart_draw=args.public_gles31_uint_restart_draw,
                   gles_uint_restart_offset_draw=args.public_gles31_uint_restart_offset_draw,
                   gles_instanced_draw=args.public_gles31_instanced_draw,
                   gles_first_vertex_instanced_draw=args.public_gles31_first_vertex_instanced_draw,
                   gles_indexed_instanced_draw=args.public_gles31_indexed_instanced_draw,
                   gles_combined_input_draw=args.public_gles31_combined_input_draw,
                   gles_divisor_draw=args.public_gles31_divisor_draw,
                   gles_depth_range_draw=args.public_gles31_depth_range_draw,
                   gles_depth_range_reversed_draw=args.public_gles31_depth_range_reversed_draw,
                   gles_depth_range_clamp_draw=args.public_gles31_depth_range_clamp_draw,
                   gles_vec3_attribute_draw=args.public_gles31_vec3_attribute_draw,
                   gles_triangle_fan_draw=args.public_gles31_triangle_fan_draw,
                   gles_offset_attribute_draw=args.public_gles31_offset_attribute_draw,
                   gles_triangle_strip_draw=args.public_gles31_triangle_strip_draw,
                   gles_line_loop_draw=args.public_gles31_line_loop_draw,
                   gles_line_strip_draw=args.public_gles31_line_strip_draw,
                   gles_first_vertex_draw=args.public_gles31_first_vertex_draw,
                   gles_vec2_attribute_draw=args.public_gles31_vec2_attribute_draw,
                   gles_uint_index_draw=args.public_gles31_uint_index_draw,
                   gles_ubyte_index_draw=args.public_gles31_ubyte_index_draw,
                   gles_invalid_index_draw=args.public_gles31_invalid_index_draw,
                   gles_invalid_instanced_draw=args.public_gles31_invalid_instanced_draw,
                   gles_normalized_attribute_draw=args.public_gles31_normalized_attribute_draw,
                   gles_offset_normalized_draw=args.public_gles31_offset_normalized_draw,
                   gles_normalized_divisor_draw=args.public_gles31_normalized_divisor_draw,
                   gles_mixed_attributes_divisor_draw=args.public_gles31_mixed_attributes_divisor_draw,
                   gles_offset_normalized_divisor_draw=args.public_gles31_offset_normalized_divisor_draw,
                   gles_divisor2_draw=args.public_gles31_divisor2_draw,
                   gles_s8_normalized_draw=args.public_gles31_s8_normalized_draw,
                   gles_f16_draw=args.public_gles31_f16_draw,
                   gles_s8_raw_draw=args.public_gles31_s8_raw_draw,
                   gles_u8_raw_draw=args.public_gles31_u8_raw_draw,
                   gles_unorm16_draw=args.public_gles31_unorm16_draw,
                   gles_snorm16_draw=args.public_gles31_snorm16_draw,
                   gles_s16_raw_draw=args.public_gles31_s16_raw_draw,
                   gles_u16_raw_draw=args.public_gles31_u16_raw_draw,
                   gles_u32_raw_draw=args.public_gles31_u32_raw_draw,
                   gles_s32_raw_draw=args.public_gles31_s32_raw_draw,
                   gles_unorm32_draw=args.public_gles31_unorm32_draw,
                   gles_snorm32_draw=args.public_gles31_snorm32_draw,
                   gles_unorm2101010_draw=args.public_gles31_unorm2101010_draw,
                   gles_uint2101010_draw=args.public_gles31_uint2101010_draw,
                   gles_fixed16_draw=args.public_gles31_fixed16_draw,
                   gles_mediump_draw=args.public_gles31_mediump_draw,
                   gles_edge_tie_draw=args.public_gles31_edge_tie_draw,
                   gles_fragcoord_draw=args.public_gles31_fragcoord_draw,
                   gles_discard_draw=args.public_gles31_discard_draw,
                   gles_pointcoord_draw=args.public_gles31_pointcoord_draw,
                   gles_index_offset_draw=args.public_gles31_index_offset_draw,
                   gles_uint_index_offset_draw=args.public_gles31_uint_index_offset_draw,
                   gles_indexed_strip_offset_draw=args.public_gles31_indexed_strip_offset_draw,
                   gles_lowp_draw=args.public_gles31_lowp_draw,
                   gles_frontfacing_draw=args.public_gles31_frontfacing_draw,
                   gles_depth_greater_draw=args.public_gles31_depth_greater_draw,
                   gles_invalid_depth_state_draw=args.public_gles31_invalid_depth_state_draw,
                   gles_s32_pure_draw=args.public_gles31_s32_pure_draw,
                   gles_u32_pure_draw=args.public_gles31_u32_pure_draw,
                   gles_u16_pure_draw=args.public_gles31_u16_pure_draw,
                   gles_s16_pure_draw=args.public_gles31_s16_pure_draw,
                   gles_u8_pure_draw=args.public_gles31_u8_pure_draw,
                   gles_s8_pure_draw=args.public_gles31_s8_pure_draw,
                   gles_depth_always_draw=args.public_gles31_depth_always_draw,
                   gles_depth_never_draw=args.public_gles31_depth_never_draw,
                   gles_depth_notequal_draw=args.public_gles31_depth_notequal_draw,
                   gles_depth_gequal_draw=args.public_gles31_depth_gequal_draw,
                   gles_depth_lequal_draw=args.public_gles31_depth_lequal_draw,
                   gles_depth_equal_draw=args.public_gles31_depth_equal_draw,
                   gles_depth_write_mask_draw=args.public_gles31_depth_write_mask_draw,
                   gles_d24_depth_quantization_draw=args.public_gles31_d24_depth_quantization_draw,
                   gles_color_mask_draw=args.public_gles31_color_mask_draw,
                   gles_color_mask_zero_draw=args.public_gles31_color_mask_zero_draw,
                   gles_blend_minmax_draw=args.public_gles31_blend_minmax_draw,
                   gles_blend_dst_color_draw=args.public_gles31_blend_dst_color_draw,
                   gles_blend_src_color_draw=args.public_gles31_blend_src_color_draw,
                   gles_blend_inv_src_color_draw=args.public_gles31_blend_inv_src_color_draw,
                   gles_blend_dst_alpha_draw=args.public_gles31_blend_dst_alpha_draw,
                   gles_blend_inv_dst_alpha_draw=args.public_gles31_blend_inv_dst_alpha_draw,
                   gles_blend_src_alpha_fract_draw=args.public_gles31_blend_src_alpha_fract_draw,
                   gles_blend_alpha_subtract_draw=args.public_gles31_blend_alpha_subtract_draw,
                   gles_blend_reverse_subtract_draw=args.public_gles31_blend_reverse_subtract_draw,
                   gles_blend_reverse_alpha_draw=args.public_gles31_blend_reverse_alpha_draw,
                   gles_blend_inv_dst_color_draw=args.public_gles31_blend_inv_dst_color_draw,
                   gles_blend_src_alpha_saturate_draw=args.public_gles31_blend_src_alpha_saturate_draw,
                   gles_blend_cull_draw=args.public_gles31_blend_cull_draw,
                   gles_blend_depth_stencil_draw=args.public_gles31_blend_depth_stencil_draw,
                   gles_blend_alpha_draw=args.public_gles31_blend_alpha_draw,
                   gles_invalid_vertex_binding_draw=args.public_gles31_invalid_vertex_binding_draw,
                   gles_invalid_attribute_binding_draw=args.public_gles31_invalid_attribute_binding_draw,
                   gles_invalid_attribute_state_draw=args.public_gles31_invalid_attribute_state_draw,
                   gles_additive_blend_draw=args.public_gles31_additive_blend_draw,
                   gles_blend_separate_draw=args.public_gles31_blend_separate_draw,
                   gles_blend_constant_draw=args.public_gles31_blend_constant_draw,
                   gles_blend_color_clamp_draw=args.public_gles31_blend_color_clamp_draw,
                   gles_blend_constant_alpha_draw=args.public_gles31_blend_constant_alpha_draw,
                   gles_blend_inv_constant_color_draw=args.public_gles31_blend_inv_constant_color_draw,
                   gles_blend_inv_constant_alpha_draw=args.public_gles31_blend_inv_constant_alpha_draw,
                   gles_blend_mask_draw=args.public_gles31_blend_mask_draw,
                   gles_blend_subtract_draw=args.public_gles31_blend_subtract_draw,
                   gles_blend_depth_draw=args.public_gles31_blend_depth_draw,
                   gles_blend_depth_scissor_draw=args.public_gles31_blend_depth_scissor_draw,
                   gles_stencil_test_draw=args.public_gles31_stencil_test_draw,
                   gles_stencil_always_draw=args.public_gles31_stencil_always_draw,
                   gles_stencil_scissor_draw=args.public_gles31_stencil_scissor_draw,
                   gles_stencil_lequal_draw=args.public_gles31_stencil_lequal_draw,
                   gles_stencil_gequal_draw=args.public_gles31_stencil_gequal_draw,
                   gles_stencil_greater_draw=args.public_gles31_stencil_greater_draw,
                   gles_stencil_less_draw=args.public_gles31_stencil_less_draw,
                   gles_stencil_notequal_draw=args.public_gles31_stencil_notequal_draw,
                   gles_invalid_stencil_state_draw=args.public_gles31_invalid_stencil_state_draw,
                   gles_stencil_two_sided_draw=args.public_gles31_stencil_two_sided_draw,
                   gles_stencil_ops_wrap_draw=args.public_gles31_stencil_ops_wrap_draw,
                   gles_blend_stencil_draw=args.public_gles31_blend_stencil_draw,
                   gles_depth_stencil_combo_draw=args.public_gles31_depth_stencil_combo_draw,
                   gles_depth_stencil_scissor_draw=args.public_gles31_depth_stencil_scissor_draw,
                   gles_invalid_blend_state_draw=args.public_gles31_invalid_blend_state_draw,
                   gles_four_attachments_draw=args.public_gles31_four_attachments_draw,
                   gles_four_attachments_scissor_draw=args.public_gles31_four_attachments_scissor_draw,
                   gles_four_attachments_blend_depth_draw=args.public_gles31_four_attachments_blend_depth_draw,
                   gles_four_attachments_blend_depth_stencil_draw=args.public_gles31_four_attachments_blend_depth_stencil_draw,
                   gles_four_attachments_blend_depth_scissor_draw=args.public_gles31_four_attachments_blend_depth_scissor_draw,
                   gles_four_attachments_independent_blend_draw=args.public_gles31_four_attachments_independent_blend_draw,
                   gles_four_attachments_independent_blend_depth_stencil_draw=args.public_gles31_four_attachments_independent_blend_depth_stencil_draw,
                   gles_clip_draw=args.public_gles31_clip_draw,
                   gles_viewport_scissor_clip_draw=args.public_gles31_viewport_scissor_clip_draw,
                   gles_invalid_viewport_scissor_draw=args.public_gles31_invalid_viewport_scissor_draw,
                   gles_clip_state_combo_draw=args.public_gles31_clip_state_combo_draw,
                   gles_line_clip_draw=args.public_gles31_line_clip_draw,
                   gles_clip_boundary_draw=args.public_gles31_clip_boundary_draw,
                   gles_line_clip_varying_draw=args.public_gles31_line_clip_varying_draw,
                   gles_invalid_clip_state_draw=args.public_gles31_invalid_clip_state_draw,
                   gles_side_clip_draw=args.public_gles31_side_clip_draw,
                   gles_point_clip_draw=args.public_gles31_point_clip_draw,
                   gles_perspective_clip_draw=args.public_gles31_perspective_clip_draw,
                   gles_perspective_extreme_varying_draw=args.public_gles31_perspective_extreme_varying_draw,
                   gles_perspective_extreme_clip_draw=args.public_gles31_perspective_extreme_clip_draw,
                   gles_clip_varying_draw=args.public_gles31_clip_varying_draw,
                   gles_scissor_clear_draw=args.public_gles31_scissor_clear_draw,
                   gles_scissor_clear_empty_draw=args.public_gles31_scissor_clear_empty_draw,
                   gles_scissor_outside_clear_draw=args.public_gles31_scissor_outside_clear_draw,
                   gles_cull_front_draw=args.public_gles31_cull_front_draw,
                   gles_cull_front_cw_draw=args.public_gles31_cull_front_cw_draw,
                   gles_invalid_cull_state_draw=args.public_gles31_invalid_cull_state_draw,
                   gles_flat_varying_draw=args.public_gles31_flat_varying_draw,
                   gles_flat_multi_draw=args.public_gles31_flat_multi_draw,
                   gles_flat_clip_draw=args.public_gles31_flat_clip_draw,
                   gles_cull_back_draw=args.public_gles31_cull_back_draw,
                   gles_cull_front_back_draw=args.public_gles31_cull_front_back_draw,
                   gles_uniform_block_draw=args.public_gles31_uniform_block_draw,
                   gles_vertex_uniform_block_draw=args.public_gles31_vertex_uniform_block_draw,
                   gles_ubo_alias_limit_draw=args.public_gles31_ubo_alias_limit_draw,
                   gles_full_resource_combo_draw=args.public_gles31_full_resource_combo_draw)
    except CleanupIncomplete:
        preserve = True
        print(f'Live consumers could not be excluded. Inputs remain at {directory}', file=sys.stderr)
        raise
    finally:
        if not preserve:
            shutil.rmtree(directory)


if __name__ == '__main__':
    main()
