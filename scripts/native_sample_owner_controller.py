#!/usr/bin/env python3
"""Keep the actual Linux sample owner live through DUT/oracle/ACK cleanup.

Low-level packet execution only. The caller must separately qualify original
ESSL compilation; a filename or CPU peer cannot establish that provenance.
"""
import argparse
from contextlib import ExitStack
import fcntl
from functools import partial
import hashlib
import os
from pathlib import Path
import re
import shutil
import signal
import struct
import subprocess
import tempfile
import time

from compute_owner_cases import GRAPHICS_ARITHMETIC_CASES, GRAPHICS_BITFIELD_CASES, NORMALIZED_PACKING_FORMATS
from native_vertex_fetch_oracle import INDEX_WIDTHS
from native_sample_owner_protocol import (strict_json, bridge_profile_bytes, held_bytes,
    retired_bytes, cleanup_authorization, final_authorization, checked_cleanup)
from native_sample_owner_oracle import (CASES, GALLIUM_RESOLVE_CASES, GALLIUM_SAMPLE_IDENTITY, PUBLIC_SAMPLE_TESTS,
                                        RGB_COLUMN_RESOLVES,
                                        SparseMemory, capture,
                                        case_owner_profile, original_gem, program, verify, verify_gallium_draw,
                                        verify_gallium_arithmetic, verify_gallium_bitfields, verify_gallium_extended_multiply,
                                        verify_gallium_half_packing, verify_gallium_normalized_packing,
                                        verify_gallium_rendered_cube_array,
                                        verify_gallium_rendered_msaa,
                                        verify_gallium_resolve, verify_gallium_sampler_array,
                                        verify_gallium_special_textures, verify_gl_vertex_capacity,
                                        verify_gl_depth_texture_draw, verify_public_advanced_blend_draw, verify_public_gl_texture_gather,
                                        verify_public_gl_combined_textures, verify_public_gl_multisample_texture_fetch,
                                        verify_public_gles_astc_draw, verify_public_gles_border_draw,
                                        verify_public_gles_texture_capacity_draw, verify_public_gles_sampler_array_draw,
                                        verify_public_gles31_multisample_draw, verify_public_gles31_cube_draw,
                                        verify_public_gles31_cube_array_draw, verify_public_gles31_scissor_draw, verify_public_gles31_scissor_clamp_draw, verify_public_gles31_scissor_empty_draw, verify_public_gles31_scissor_outside_draw, verify_public_gles31_scissor_negative_origin_draw, verify_public_gles31_viewport_draw, verify_public_gles31_viewport_negative_draw, verify_public_gles31_viewport_clamp_draw, verify_public_gles31_viewport_boundary_draw, verify_public_gles31_viewport_min_origin_draw,
                                        verify_public_gles31_line_draw, verify_public_gles31_line_endpoint_precision_draw, verify_public_gles31_point_draw, verify_public_gles31_point_subpixel_boundary_draw, verify_public_gles31_point_size_clamp_draw, verify_public_gles31_nan_point_size_draw, verify_public_gles31_zero_point_size_draw, verify_public_gles31_point_max_draw, verify_public_gles31_point_sizes_draw, verify_public_gles31_wide_line_draw, verify_public_gles31_wide_line_max_draw,
                                        verify_public_gles31_invalid_line_width_draw,
                                        verify_public_gles31_polygon_offset_draw,
                                        verify_public_gles31_polygon_offset_equal_draw,
                                        verify_public_gles31_polygon_offset_subunit_draw,
                                        verify_public_gles31_polygon_offset_factor_draw,
                                        verify_public_gles31_polygon_offset_units_draw,
                                        verify_public_gles31_d32f_polygon_offset_draw,
                                        verify_public_gles31_polygon_offset_point_bypass_draw,
                                        verify_public_gles31_polygon_offset_line_bypass_draw,
                                        verify_public_gles31_polygon_offset_no_depth_bypass_draw,
                                        verify_public_gles31_polygon_offset_frag_depth_bypass_draw,
                                        verify_public_gles31_polygon_offset_positive_draw,
                                        verify_public_gles31_polygon_offset_slope_draw,
                                        verify_public_gles31_base_vertex_draw,
                                        verify_public_gles31_restart_draw,
                                        verify_public_gles31_ubyte_restart_draw,
                                        verify_public_gles31_ubyte_restart_offset_draw,
                                        verify_public_gles31_instanced_restart_draw,
                                        verify_public_gles31_uint_restart_draw,
                                        verify_public_gles31_uint_restart_offset_draw,
                                        verify_public_gles31_instanced_draw,
                                        verify_public_gles31_first_vertex_instanced_draw,
                                        verify_public_gles31_indexed_instanced_draw,
                                        verify_public_gles31_combined_input_draw,
                                        verify_public_gles31_divisor_draw,
                                        verify_public_gles31_depth_range_draw,
                                        verify_public_gles31_depth_range_reversed_draw,
                                        verify_public_gles31_depth_range_clamp_draw,
                                        verify_public_gles31_vec3_attribute_draw,
                                        verify_public_gles31_vec2_attribute_draw,
                                        verify_public_gles31_uint_index_draw,
                                        verify_public_gles31_ubyte_index_draw,
                                        verify_public_gles31_invalid_index_draw,
                                        verify_public_gles31_invalid_instanced_draw,
                                        verify_public_gles31_normalized_attribute_draw,
                                        verify_public_gles31_offset_normalized_draw,
                                        verify_public_gles31_normalized_divisor_draw,
                                        verify_public_gles31_mixed_attributes_divisor_draw,
                                        verify_public_gles31_offset_normalized_divisor_draw,
                                        verify_public_gles31_divisor2_draw,
                                        verify_public_gles31_s8_normalized_draw,
                                        verify_public_gles31_f16_draw,
                                        verify_public_gles31_s8_raw_draw,
                                        verify_public_gles31_u8_raw_draw,
                                        verify_public_gles31_unorm16_draw,
                                        verify_public_gles31_snorm16_draw,
                                        verify_public_gles31_s16_raw_draw,
                                        verify_public_gles31_u16_raw_draw,
                                        verify_public_gles31_u32_raw_draw,
                                        verify_public_gles31_s32_raw_draw,
                                        verify_public_gles31_unorm32_draw,
                                        verify_public_gles31_snorm32_draw,
                                        verify_public_gles31_unorm2101010_draw,
                                        verify_public_gles31_uint2101010_draw,
                                        verify_public_gles31_fixed16_draw,
                                        verify_public_gles31_mediump_draw,
                                        verify_public_gles31_uniform_block_draw,
                                        verify_public_gles31_vertex_uniform_block_draw,
                                        verify_public_gles31_full_input_draw,
                                        verify_public_gles31_full_resource_combo_draw,
                                        verify_public_gles31_ubo_alias_limit_draw,
                                        verify_public_gles31_edge_tie_draw,
                                        verify_public_gles31_fragcoord_draw,
                                        verify_public_gles31_discard_draw,
                                        verify_public_gles31_projective_draw,
                                        verify_public_gles31_mip_sampler_draw,
                                        GLES_UPLOAD_FORMATS, verify_public_gles31_uploads,
                                        verify_public_gles32_fragment_draw,
                                        verify_public_gles31_pointcoord_draw,
                                        verify_public_gles31_index_offset_draw,
                                        verify_public_gles31_uint_index_offset_draw,
                                        verify_public_gles31_indexed_strip_offset_draw,
                                        verify_public_gles31_lowp_draw,
                                        verify_public_gles31_frontfacing_draw,
                                        verify_public_gles31_s32_pure_draw,
                                        verify_public_gles31_u32_pure_draw,
                                        verify_public_gles31_u16_pure_draw,
                                        verify_public_gles31_s16_pure_draw,
                                        verify_public_gles31_u8_pure_draw,
                                        verify_public_gles31_s8_pure_draw,
                                        verify_public_gles31_depth_greater_draw,
                                        verify_public_gles31_invalid_depth_state_draw,
                                        verify_public_gles31_depth_always_draw,
                                        verify_public_gles31_depth_never_draw,
                                        verify_public_gles31_depth_notequal_draw,
                                        verify_public_gles31_depth_gequal_draw,
                                        verify_public_gles31_depth_lequal_draw,
                                        verify_public_gles31_depth_equal_draw,
                                        verify_public_gles31_depth_write_mask_draw,
                                        verify_public_gles31_d24_depth_quantization_draw,
                                        verify_public_gles31_color_mask_draw,
                                        verify_public_gles31_color_mask_zero_draw,
                                        verify_public_gles31_blend_minmax_draw,
                                        verify_public_gles31_blend_dst_color_draw,
                                        verify_public_gles31_blend_src_color_draw,
                                        verify_public_gles31_blend_inv_src_color_draw,
                                        verify_public_gles31_blend_dst_alpha_draw,
                                        verify_public_gles31_blend_inv_dst_alpha_draw,
                                        verify_public_gles31_blend_src_alpha_fract_draw,
                                        verify_public_gles31_blend_alpha_subtract_draw,
                                        verify_public_gles31_blend_reverse_subtract_draw,
                                        verify_public_gles31_blend_reverse_alpha_draw,
                                        verify_public_gles31_blend_inv_dst_color_draw,
                                        verify_public_gles31_blend_cull_draw,
                                        verify_public_gles31_blend_src_alpha_saturate_draw,
                                        verify_public_gles31_blend_alpha_draw,
                                        verify_public_gles31_invalid_vertex_binding_draw,
                                        verify_public_gles31_invalid_attribute_binding_draw,
                                        verify_public_gles31_invalid_attribute_state_draw,
                                        verify_public_gles31_additive_blend_draw,
                                        verify_public_gles31_blend_separate_draw,
                                        verify_public_gles31_blend_constant_draw,
                                        verify_public_gles31_blend_color_clamp_draw,
                                        verify_public_gles31_blend_color_clamp_draw,
                                        verify_public_gles31_blend_constant_alpha_draw,
                                        verify_public_gles31_blend_inv_constant_color_draw,
                                        verify_public_gles31_blend_inv_constant_alpha_draw,
                                        verify_public_gles31_blend_mask_draw,
                                        verify_public_gles31_blend_subtract_draw,
                                        verify_public_gles31_blend_depth_draw,
                                        verify_public_gles31_blend_depth_scissor_draw,
                                        verify_public_gles31_stencil_test_draw,
                                        verify_public_gles31_stencil_always_draw,
                                        verify_public_gles31_stencil_scissor_draw,
                                        verify_public_gles31_stencil_lequal_draw,
                                        verify_public_gles31_stencil_gequal_draw,
                                        verify_public_gles31_stencil_greater_draw,
                                        verify_public_gles31_stencil_less_draw,
                                        verify_public_gles31_stencil_notequal_draw,
                                        verify_public_gles31_invalid_stencil_state_draw,
                                        verify_public_gles31_stencil_two_sided_draw,
                                        verify_public_gles31_stencil_ops_wrap_draw,
                                        verify_public_gles31_blend_stencil_draw,
                                        verify_public_gles31_blend_depth_stencil_draw,
                                        verify_public_gles31_depth_stencil_combo_draw,
                                        verify_public_gles31_depth_stencil_scissor_draw,
                                        verify_public_gles31_invalid_blend_state_draw,
                                        verify_public_gles31_four_attachments_draw,
                                        verify_public_gles31_four_attachments_scissor_draw,
                                        verify_public_gles31_four_attachments_blend_depth_draw,
                                        verify_public_gles31_four_attachments_blend_depth_stencil_draw,
                                        verify_public_gles31_four_attachments_blend_depth_scissor_draw,
                                        verify_public_gles31_four_attachments_independent_blend_draw,
                                        verify_public_gles31_four_attachments_independent_blend_depth_stencil_draw,
                                        verify_public_gles31_polygon_offset_stencil_only_bypass_draw,
                                        verify_public_gles31_shared_edge_clip_draw,
                                        verify_public_gles31_clip_draw,
                                        verify_public_gles31_viewport_scissor_clip_draw,
                                        verify_public_gles31_invalid_viewport_scissor_draw,
                                        verify_public_gles31_clip_state_combo_draw,
                                        verify_public_gles31_line_clip_draw,
                                        verify_public_gles31_clip_boundary_draw,
                                        verify_public_gles31_line_clip_varying_draw,
                                        verify_public_gles31_invalid_clip_state_draw,
                                        verify_public_gles31_side_clip_draw,
                                        verify_public_gles31_point_clip_draw,
                                        verify_public_gles31_perspective_clip_draw,
                                        verify_public_gles31_perspective_extreme_varying_draw,
                                        verify_public_gles31_perspective_extreme_clip_draw,
                                        verify_public_gles31_clip_varying_draw,
                                        verify_public_gles31_scissor_clear_draw,
                                        verify_public_gles31_scissor_clear_empty_draw,
                                        verify_public_gles31_scissor_outside_clear_draw,
                                        verify_public_gles31_cull_front_draw,
                                        verify_public_gles31_cull_front_cw_draw,
                                        verify_public_gles31_invalid_cull_state_draw,
                                        verify_public_gles31_cull_back_draw,
                                        verify_public_gles31_cull_front_back_draw,
                                        verify_public_gles31_flat_varying_draw,
                                        verify_public_gles31_flat_multi_draw,
                                        verify_public_gles31_flat_clip_draw,
                                        verify_public_gles31_triangle_fan_draw,
                                        verify_public_gles31_offset_attribute_draw,
                                        verify_public_gles31_triangle_strip_draw,
                                        verify_public_gles31_line_loop_draw,
                                        verify_public_gles31_line_strip_draw,
                                        verify_public_gles31_first_vertex_draw,
                                        verify_public_gles31_facing_cull_draw,
                                        verify_public_gles_runtime_gather_draw, verify_public_gles_srgb_decode_draw,
                                        verify_public_gles_stencil_draw,
                                        verify_public_gles_stencil_raster,
                                        verify_public_indexed_blend_draw, verify_typed_mrt, TYPED_MRT_GROUPS,
                                        verify_public_multisample_draw, verify_public_attachmentless_draw,
                                        verify_public_multisample_resolve)
from owner_process_lifetime import CleanupIncomplete, stop_group, remove_container
from owner_resource_contract import (SAMPLE_INTERPOLATION_PROFILE, SAMPLE_PROFILE, SAMPLE_RASTER_MASK_PROFILE,
                                     SAMPLE_PIXEL_MASK_PROFILE, SAMPLE_CENTER_COVERAGE_PROFILE,
                                     SAMPLE_JOINT_GEOMETRY_PROFILE, SAMPLE_JOINT_DITHER_PROFILE,
                                     SAMPLE_JOINT_BUFFER_PROFILE, SAMPLE_JOINT_RESOURCE_PROFILE)

ROOT = Path(__file__).resolve().parents[1]
PUBLIC_DESKTOP_TEXTURE_CASES = ('texture gather', 'multisample texture fetch', 'combined texture targets')
DITHER_CASES = ('dither-on', 'dither-off')


def require(value, message):
    if not value:
        raise ValueError(message)


def atomic(path, data):
    require(not path.exists() and not path.is_symlink(), 'pre-existing sample response')
    temporary = path.with_suffix(path.suffix + '.tmp')
    with temporary.open('xb') as stream:
        stream.write(data)
    os.link(temporary, path)
    temporary.unlink()


def regular(path):
    require(path.is_file() and not path.is_symlink(), 'missing/aliased input: ' + str(path))
    return path


def wait_file(path, bridge, executor, timeout):
    deadline = time.monotonic() + timeout
    while not path.exists():
        require(not (path.parent / 'error').exists(), 'producer reported active sample failure')
        require(bridge.poll() is None, 'producer exited with a live sample owner')
        require(executor is None or executor.poll() is None, 'executor exited before ' + path.name)
        require(time.monotonic() < deadline, 'timeout waiting for ' + path.name)
        time.sleep(.05)
    regular(path)
    require(bridge.poll() is None, 'producer exited before receipt ' + path.name)


def lock_owner(qualification, *, owner_profile=SAMPLE_PROFILE):
    record = strict_json(qualification)
    require(record.get('schema') == 'opengpu-owner-executor-v1' and
            record.get('kind') == 'native-sample' and record.get('profile') == owner_profile and
            record.get('source_root') == str(ROOT), 'wrong sample executor qualification/source')
    owner = Path(record['owner_output']).resolve(strict=True)
    target = owner / 'executors/native-sample'
    require(qualification.resolve(strict=True) == target / 'qualification.json' and
            target.resolve(strict=True) == target, 'qualification does not name exact prepared sample owner')
    locks = []
    try:
        for path in (owner / '.lock', target / '.lock'):
            require(not path.is_symlink(), 'sample owner lock must not be aliased')
            lock = path.open('a'); locks.append(lock)
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        return locks
    except BaseException:
        for lock in locks:
            lock.close()
        raise


def digest(path):
    return hashlib.sha256(regular(path).read_bytes()).digest()


def gl_readback_payload(after, allocations):
    payload = bytearray(b'OGGLRB01')
    for allocation in allocations:
        physical, size = original_gem(after, allocation)
        payload.extend(struct.pack('<QQ', physical, size))
        payload.extend(after.read(physical, size))
    return payload


def continued_gl_job(directory, results, bridge, running, observed, timeout, first_command, satp,
                     draw_image, draw_image_digest, *, owner_profile, verify_case, draw, read_textures=False):
    from compute_owner_oracle import verify_continued_memory
    from native_sample_graphics_protocol import admission_bytes

    stem = 'record-1'
    upload = directory / (stem + '.append.memory')
    mappings = directory / (stem + '.append.ptes')
    packet = directory / (stem + '.capture')
    layout = directory / ('second-draw-inputs.json' if draw else 'resolve-inputs.json')
    program_paths = tuple(directory / name for name in ('second-vs.words', 'second-fs.words')) if draw else ()
    baseline = results / (stem + '.before.memory')
    guarded = (upload, mappings, packet, layout, baseline, *program_paths)
    textures = directory / 'gl-fragment-textures.json'
    if read_textures:
        guarded += (textures,)
    for path in guarded:
        wait_file(path, bridge, running, timeout)
    identities = [digest(path) for path in guarded]
    capture_data = packet.read_bytes()
    description = strict_json(layout)
    if read_textures:
        description['textures'] = strict_json(textures)
    _, registers, _ = capture(capture_data, observed, owner_profile=owner_profile)
    require(registers[0x14c] == registers[0x150] == satp and digest(draw_image) == draw_image_digest,
            'second OpenGL command did not continue the original protected draw')
    verify_second = partial(verify_case, description=description, capture_data=capture_data,
                            observed_profile=observed, owner_profile=owner_profile)
    if draw:
        verify_second = partial(verify_second, programs=tuple(path.read_bytes() for path in program_paths))
        images = description['colors']
    else:
        images = (description['destination'],)
    with SparseMemory(draw_image) as previous, SparseMemory(upload) as added, SparseMemory(baseline) as before:
        verify_continued_memory(previous, added, before, mappings.read_bytes(), satp)
        command = verify_second(before, None)
    require(command != first_command and [digest(path) for path in guarded] == identities,
            'second OpenGL command reused the first command or changed its inputs')
    atomic(directory / (stem + '.admit'), admission_bytes(capture_data))
    held_path = directory / (stem + '.held.json')
    wait_file(held_path, bridge, running, timeout)
    held = strict_json(held_path)
    require(held.get('commandId') == command and held.get('gnx', [])[6:9] == [1, 2, 2],
            'second OpenGL held receipt changed the command or context')
    atomic(directory / (stem + '.held.response'),
           held_bytes(held, owner_profile=owner_profile, record=1))
    retired_path = directory / (stem + '.retired.json')
    wait_file(retired_path, bridge, running, timeout)
    response = retired_bytes(strict_json(retired_path), held, owner_profile=owner_profile, record=1)
    require([digest(path) for path in guarded] == identities and digest(draw_image) == draw_image_digest,
            'original inputs changed during the second OpenGL command')
    with SparseMemory(baseline) as before, SparseMemory(regular(results / (stem + '.memory'))) as after:
        require(verify_second(before, after) == command, 'second OpenGL command changed its identity')
        readback = gl_readback_payload(after, images)
    require(bridge.poll() is None and running.poll() is None, 'OpenGL owner exited before guard verification')
    atomic(directory / (stem + '.retired.response'), response)
    return readback


def run(args, *, owner_profile, input_name, source_paths, verify_case, context, backend=None,
        geometry_feedback=False, gl_color_readback=False, public_multisample=None, depth_texture=False,
        typed_mrt=None,
        screen_linear=False, depth_rows=4, depth_bits=16, shadow_compare='lequal', legacy_clamp=False,
        gles_sample_rate=False, indexed_blend=False, advanced_blend=False, public_gles_textures=None,
        gallium_textures=None, attachmentless=False, fragment_images=False, robust_fragment=False):
    require(0 < args.timeout <= 86400, 'timeout must be 1..86400 seconds')
    executor = regular(args.executor.absolute())
    qualification = regular(args.executor_qualification.absolute())
    joint_rtl = getattr(args, 'joint_verilator_rtl', None)
    default_shadow = getattr(args, 'default_shadow_capability', False)
    blend_draws = indexed_blend or advanced_blend
    dual_stage_msaa = public_multisample == 'dual-stage'
    rendered_msaa = gallium_textures == 'rendered-msaa'
    rendered_cube = gallium_textures == 'rendered-cube-array'
    rendered_texture = rendered_msaa or rendered_cube
    rgb_columns = args.gallium_resolve in RGB_COLUMN_RESOLVES
    two_draws = depth_texture or blend_draws or rendered_texture
    dither_test = public_multisample in DITHER_CASES
    resource_bounds = owner_profile == SAMPLE_JOINT_RESOURCE_PROFILE
    buffer_profile = resource_bounds or owner_profile == SAMPLE_JOINT_BUFFER_PROFILE
    stores = args.public_gles31_combined_stores or args.public_gles32_robust_combined_stores
    combined = args.public_gles31_combined_outputs or stores
    fragment_buffers = buffer_profile and not public_gles_textures and not args.gallium_integer_arithmetic
    require(dither_test == (owner_profile == SAMPLE_JOINT_DITHER_PROFILE),
            'the ordered dither draw requires an explicit GSS7 profile')
    require((joint_rtl is not None) == (owner_profile in (
                SAMPLE_JOINT_GEOMETRY_PROFILE, SAMPLE_JOINT_DITHER_PROFILE, SAMPLE_JOINT_BUFFER_PROFILE, SAMPLE_JOINT_RESOURCE_PROFILE)),
            'joint sample replays require the matching shared Verilator RTL and profile')
    require(not screen_linear or joint_rtl is not None, 'screen-linear replay requires the shared Verilator model')
    require(shadow_compare != 'none' or joint_rtl is not None,
            'fixed-depth filtering replay requires the shared Verilator model')
    require(not gles_sample_rate or joint_rtl is not None,
            'GLES sample-rate replay requires the shared Verilator model')
    require(not blend_draws or joint_rtl is not None,
            'public blending replay requires the shared Verilator model')
    require(not gallium_textures or joint_rtl is not None,
            'ordinary Gallium texture replay requires the shared Verilator model')
    if joint_rtl is not None:
        from qualify_native_joint_geometry_live import (VERILATOR_LOCK, check_inputs,
            observe_es32_capabilities, observe_graphics_capabilities, verilator_qualification)
        joint_rtl = joint_rtl.resolve(strict=True)
        require(qualification == qualification.parent.resolve(strict=True) / 'executor.json' and backend in (None, 'verilator'),
                'wrong shared Verilator qualification')
    else:
        require(args.executor_checker and args.executor_checker_python, 'sample replay requires its guarded source checker')
        checker = args.executor_checker.resolve(strict=True)
        require(checker == ROOT / 'scripts/prepare_owner_executor.py', 'sample controller requires its original guarded source checker')
        checker_python = regular(args.executor_checker_python.resolve(strict=True))
    command = strict_json(regular(args.bridge_command))
    require(type(command) is list and command and all(type(x) is str and x for x in command) and
            any('{ipc}' in x for x in command), 'bridge command must consume exact active IPC directory')
    docker = Path(command[0]).name == 'docker'
    require(not docker or (args.bridge_container_name and
            re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_-]*', args.bridge_container_name) and
            len(command) > 3 and command[1] == 'run' and command.count('--name') == 1 and
            not any(x.startswith('--name=') for x in command) and
            command.index('--name') + 1 < len(command) and
            command[command.index('--name') + 1] == args.bridge_container_name), 'Docker bridge requires one exact owned container name')
    require(not args.bridge_container_name or docker, 'container cleanup requires direct Docker bridge argv')
    if docker:
        command[2:2] = ['--env', 'OPENGPU_NATIVE_HOST_TIMEOUT']
    gpu = next(p for p in (ROOT, *ROOT.parents) if (p / '.git').is_dir())
    parent = gpu / '.artifacts'; parent.mkdir(exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix='ns', dir=parent))
    env = dict(os.environ, TMPDIR=str(directory), OPENGPU_NATIVE_HOST_TIMEOUT=str(args.timeout), PYTHONDONTWRITEBYTECODE='1')
    bridge = running = None
    locks = []
    def terminate(_signal, _frame):
        raise KeyboardInterrupt('sample qualification terminated')
    previous = signal.signal(signal.SIGTERM, terminate)
    capability_inputs = {}

    backend_args = [] if backend is None else ['--backend', backend]

    def qualified(log):
        if joint_rtl is not None:
            selected, _, _, sample_transport = verilator_qualification(qualification.parent, joint_rtl,
                require_advanced_blend=advanced_blend, ordered_dither=dither_test or buffer_profile,
                fragment_buffers=buffer_profile, resource_bounds=resource_bounds)
            require(selected == executor and sample_transport,
                    'replay requires the matching shared sample and joint geometry executor')
            check_inputs(capability_inputs)
            return
        if backend is not None:
            require(strict_json(qualification).get('backend', 'flashsim') == backend,
                    'sample executor backend changed')
        subprocess.run([checker_python, checker, '--stage', 'check', '--kind', 'native-sample',
            '--qualification', qualification, '--executor', executor, *backend_args], env=env,
            stdout=log, stderr=subprocess.STDOUT, timeout=args.timeout, check=True)

    try:
        with (directory / 'probe.log').open('w') as log:
            probe_mode = '--probe-profile'
            if joint_rtl is not None:
                lock = regular(qualification.parent / VERILATOR_LOCK).open('rb')
                locks.append(lock)
                fcntl.flock(lock, fcntl.LOCK_SH | fcntl.LOCK_NB)
                probe_mode = '--probe-sample-profile'
            else:
                qualified(log)
                locks = lock_owner(qualification, owner_profile=owner_profile)
            qualified(log)
            subprocess.run([executor, probe_mode, directory / 'profile.json'], env=env,
                stdout=log, stderr=subprocess.STDOUT, timeout=args.timeout, check=True)
        observed = strict_json(directory / 'profile.json')
        joint_profile = strict_json(regular(qualification.parent / 'profile.json')) if joint_rtl is not None else None
        packet = bridge_profile_bytes(observed, owner_profile=owner_profile, joint_profile=joint_profile)
        if screen_linear:
            packet += observe_graphics_capabilities(qualification.parent, directory, capability_inputs,
                                                    kind='fragment-input')
        if (attachmentless or shadow_compare == 'none' or default_shadow or gles_sample_rate or advanced_blend or public_gles_textures or
                typed_mrt is not None or public_multisample == 'polygon-offset' or dither_test or fragment_buffers or
                gallium_textures or (indexed_blend and depth_bits == 32) or
                args.gallium_resolve in ('d32f', 'd32fs8')):
            texture_capabilities = observe_graphics_capabilities(qualification.parent, directory, capability_inputs,
                                                                 kind='fixed-depth-filtering')
            if gallium_textures in ('sampler-array', 'special-textures') or rendered_msaa:
                features = struct.unpack_from('<I', texture_capabilities, 8 + 4 * (8 + 14))[0]
                if rendered_msaa:
                    require(features & (1 << 9), 'DUT did not advertise interleaved multisample texture views')
                else:
                    require(features & (1 << 8), 'DUT did not advertise ordinary fragment sampler arrays')
            if gallium_textures == 'packed-stencil':
                count, features = struct.unpack_from('<2I', texture_capabilities, 8 + 4 * (8 + 13))
                require(95 <= count <= 128 and features & (1 << 10),
                        'DUT did not advertise packed stencil texture views')
            packet += texture_capabilities
        if public_gles_textures in ('3.1 line-guard-band draw', '3.1 point-guard-band draw',
                                    '3.2 helper-derivatives draw', '3.2 fused-rounding draw',
                                    '3.2 stage-precision draw', '3.2 region-copy draw', '3.2 multisample-copy draw',
                                    '3.2 typed-blit draw'):
            packet += observe_graphics_capabilities(qualification.parent, directory, capability_inputs,
                                                    kind='raster')
        if robust_fragment or (public_gles_textures and public_gles_textures.startswith('3.2 ')):
            packet += observe_es32_capabilities(qualification.parent, directory, capability_inputs)
        elif public_gles_textures and public_gles_textures.startswith(('native ASTC', 'native ETC2')):
            packet += observe_graphics_capabilities(qualification.parent, directory, capability_inputs,
                                                    kind='texture-formats')
        if blend_draws or dual_stage_msaa or typed_mrt is not None or public_gles_textures in ('3.1 dual-stage-indexed draw',
                '3.1 shared-edge-clip draw', '3.1 shared-edge-clip-cw draw',
                '3.1 additive-blend draw', '3.1 blend-separate draw', '3.1 blend-constant draw', '3.1 blend-color-clamp draw', '3.1 blend-color-clamp draw', '3.1 blend-constant-alpha draw', '3.1 blend-inv-constant-color draw', '3.1 blend-inv-constant-alpha draw', '3.1 blend-mask draw', '3.1 blend-subtract draw', '3.1 blend-depth draw', '3.1 invalid-blend-state draw', '3.1 blend-depth-scissor draw', '3.1 blend-alpha draw', '3.1 blend-reverse-subtract draw', '3.1 blend-minmax draw', '3.1 blend-dst-color draw', '3.1 blend-src-color draw', '3.1 blend-inv-src-color draw', '3.1 blend-dst-alpha draw', '3.1 blend-inv-dst-alpha draw', '3.1 blend-src-alpha-fract draw', '3.1 blend-stencil draw', '3.1 blend-depth-stencil draw', '3.1 four-attachments-blend-depth draw', '3.1 four-attachments-blend-depth-stencil draw', '3.1 four-attachments-blend-depth-scissor draw', '3.1 four-attachments-independent-blend draw', '3.1 four-attachments-independent-blend-depth-stencil draw', '3.1 blend-alpha-subtract draw', '3.1 blend-reverse-alpha draw', '3.1 blend-inv-dst-color draw', '3.1 blend-cull draw', '3.1 blend-src-alpha-saturate draw', '3.1 color-mask-zero draw'):
            packet += observe_graphics_capabilities(qualification.parent, directory, capability_inputs,
                                                    kind='indexed-blend')
        atomic(directory / 'profile.bin', packet)
        with (directory / 'bridge.log').open('w') as log, (directory / 'execution.log').open('w') as output:
            bridge = subprocess.Popen([x.replace('{ipc}', str(directory)) for x in command], env=env,
                stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
            wait_file(directory / 'READY', bridge, None, args.timeout)
            for name in ('union.memory', 'record-0.capture', input_name):
                wait_file(directory / name, bridge, None, args.timeout)
            packets = [regular(Path(str(path).replace('{ipc}', str(directory))).absolute())
                       for path in source_paths]
            original = tuple(packet.read_bytes() for packet in packets)
            description = strict_json(directory / input_name)
            guarded = [*packets, directory / 'record-0.capture', directory / input_name, directory / 'union.memory']
            if public_multisample == 'textures' or (public_gles_textures and
                    public_gles_textures != 'standalone stencil raster') or (
                    gallium_textures and not rendered_texture):
                textures = directory / 'gl-fragment-textures.json'
                wait_file(textures, bridge, None, args.timeout)
                description['textures'] = strict_json(textures)
                guarded.append(textures)
            if fragment_buffers:
                buffers = directory / ('gl-fragment-images.json' if fragment_images else 'gl-fragment-buffers.json')
                wait_file(buffers, bridge, None, args.timeout)
                description['image_views' if fragment_images else 'buffers'] = strict_json(regular(buffers))
                guarded.append(buffers)
                if combined:
                    storage = directory / 'gl-fragment-storage.json'
                    wait_file(storage, bridge, None, args.timeout)
                    description['storage'] = strict_json(regular(storage))
                    guarded.append(storage)
            if attachmentless:
                wait_file(directory / 'visibility.actions', bridge, None, args.timeout)
                wire = regular(directory / 'visibility.actions').read_bytes()
                require(len(wire) >= 36, 'truncated visibility trace')
                magic, page, root, identity, cookie, begin, end = struct.unpack_from('<8sQ5I', wire)
                require(magic == b'OGVQDRW1' and 0 < begin <= 4096 and 0 < end <= 4096 and
                        len(wire) == 36 + 16 * (begin + end) and page and not page & 4095 and
                        identity == context[0] and cookie, 'invalid visibility trace identity or extent')
                description['visibility'] = dict(physical=page, root=root, context=identity, cookie=cookie)
                guarded.append(directory / 'visibility.actions')
            capture_data = (directory / 'record-0.capture').read_bytes()
            with SparseMemory(directory / 'union.memory') as before:
                command_id = verify_case(before, None, description, original, capture_data, observed)
                if geometry_feedback:
                    from native_geometry_feedback_oracle import SNAPSHOTS
                    from native_geometry_owner_oracle import feedback_plan, verify_feedback_run
                    plan = directory / 'geometry-feedback.plan'
                    atomic(plan, feedback_plan(before, description, original, capture_data, observed))
                    guarded.append(plan)
            identities = [digest(path) for path in guarded]
            qualified(output)
            results = directory / 'results'
            mode = '--active-owner'
            continued = public_multisample is not None or two_draws or rgb_columns
            if attachmentless:
                mode = '--active-gl-visibility'
            elif geometry_feedback:
                mode = '--active-geometry-feedback'
            elif public_multisample or blend_draws or rendered_texture or rgb_columns:
                mode = '--active-gl-multisample'
            elif depth_texture:
                mode = '--active-gl-depth-texture'
            visibility_samples = [str(args.samples)] if attachmentless and args.samples in (2, 4) else []
            running = subprocess.Popen([executor, mode, directory / 'union.memory', results, directory, *visibility_samples],
                env=env, stdout=output, stderr=subprocess.STDOUT, start_new_session=True)
            wait_file(directory / 'record-0.held.json', bridge, running, args.timeout)
            held = strict_json(directory / 'record-0.held.json')
            require(held.get('commandId') == command_id and held.get('gnx', [])[6:9] == list(context),
                    'actual held receipt changed original enqueue/context identity')
            atomic(directory / 'record-0.held.response', held_bytes(held, owner_profile=owner_profile))
            wait_file(directory / 'record-0.retired.json', bridge, running, args.timeout)
            retired = strict_json(directory / 'record-0.retired.json')
            response = retired_bytes(retired, held, owner_profile=owner_profile)
            if geometry_feedback:
                feedback = directory / 'geometry-feedback.json'
                wait_file(feedback, bridge, running, args.timeout)
            require([digest(path) for path in guarded] == identities, 'original live source inputs changed during DUT execution')
            gl_color = None
            with SparseMemory(directory / 'union.memory') as before, SparseMemory(regular(results / 'record-0.memory')) as after:
                require(verify_case(before, after, description, original, capture_data, observed) == command_id,
                        'returned sample verification changed the command identity')
                if gl_color_readback:
                    allocations = list(description['colors'])
                    if fragment_buffers:
                        views = description['image_views'] if fragment_images else description['buffers']['views']
                        allocations.extend(view['allocation'] for view in views)
                        if combined:
                            allocations.extend(view['allocation'] for view in description['storage'])
                    gl_color = gl_readback_payload(after, allocations)
                if geometry_feedback:
                    with ExitStack() as observations:
                        snapshots = {name: observations.enter_context(
                            SparseMemory(regular(results / ('feedback-' + name + '.memory'))))
                            for name in SNAPSHOTS}
                        verify_feedback_run(before, snapshots, description, original, capture_data,
                                            observed, strict_json(feedback))
            require(bridge.poll() is None and running.poll() is None, 'owner did not remain live through sample/GNY2/guard oracles')
            draw_image = results / 'record-0.memory'
            draw_image_digest = digest(draw_image) if continued else None
            atomic(directory / 'record-0.retired.response', response)
            records = 1
            if attachmentless:
                wait_file(directory / 'visibility.result', bridge, running, args.timeout)
                result = regular(directory / 'visibility.result').read_bytes()
                query = description['visibility']
                require(len(result) == 72 and result[:8] == b'OGVQRES1' and
                        struct.unpack_from('<16I', result, 8) ==
                        (0x47514f02, 64, query['context'], query['cookie'], 1, 16 * (args.samples or 1), 0, query['root'], *([0] * 8)),
                        'Mesa attachmentless device count or query identity changed')
            if continued:
                _, registers, _ = capture(capture_data, observed, owner_profile=owner_profile)
                if rgb_columns:
                    verify_second = partial(verify_gallium_resolve, programs=(), case=args.gallium_resolve,
                                            previous=description)
                elif depth_texture:
                    verify_second = partial(verify_gl_depth_texture_draw, original_depth=description['colors'][1],
                        depth_rows=depth_rows, depth_bits=depth_bits, shadow_compare=shadow_compare,
                        legacy_clamp=legacy_clamp, gles=args.gles_depth_texture)
                elif blend_draws:
                    verify_second = partial(verify_case, original_colors=description['colors'])
                elif rendered_texture:
                    verify_second = partial(verify_case, original_attachment=description['colors'][0])
                else:
                    verify_second = partial(verify_public_multisample_resolve,
                        source_allocation=description['colors'][1 if dual_stage_msaa else 0],
                        dual_stage=dual_stage_msaa,
                        stencil=public_multisample == 'stencil', center=public_multisample == 'center',
                        textured=public_multisample == 'textures',
                        polygon_offset=public_multisample == 'polygon-offset',
                        dither=(public_multisample == 'dither-on') if dither_test else None,
                        sample_test=public_multisample if public_multisample in PUBLIC_SAMPLE_TESTS else None,
                        samples=args.samples or 4,
                        same_rect=gles_sample_rate or dual_stage_msaa or public_multisample == 'polygon-offset' or dither_test)
                gl_color = continued_gl_job(directory, results, bridge, running, observed, args.timeout,
                    command_id, registers[0x14c], draw_image, draw_image_digest, owner_profile=owner_profile,
                    verify_case=verify_second, draw=two_draws, read_textures=rendered_msaa)
                require([digest(path) for path in guarded] == identities, 'first OpenGL draw inputs changed')
                records = 2
            atomic(directory / 'oracle-authorized.response', cleanup_authorization(records))
            wait_file(directory / 'cleanup.json', bridge, running, args.timeout)
            checked_cleanup(strict_json(directory / 'cleanup.json'), records=records)
            require(running.wait(timeout=args.timeout) == 0, 'actual executor rejected sample context cleanup')
            require(bridge.poll() is None, 'producer freed source leases before observed cleanup')
            qualified(output)
            if gl_color is not None:
                atomic(directory / 'gl-vertex-readback.bin', gl_color)
            atomic(directory / 'final-authorized.response', final_authorization(records))
            require(bridge.wait(timeout=args.timeout) == 0, 'producer rejected final observed cleanup')
            if attachmentless:
                require('Mesa attachmentless device visibility: PASS' in (directory / 'bridge.log').read_text(),
                        'Mesa did not confirm the original query count')
            if public_gles_textures:
                producer_case = ('standalone stencil texture' if public_gles_textures.startswith('standalone stencil ')
                                 else public_gles_textures)
                api = 'OpenGL' if public_gles_textures in PUBLIC_DESKTOP_TEXTURE_CASES else 'OpenGL ES'
                confirmation = f'Default {api} {producer_case} completed with device readback.'
                require(confirmation in (directory / 'bridge.log').read_text(),
                        'texture producer did not confirm readback')
                if public_gles_textures in ('native ASTC block modes', 'native ASTC sRGB block modes'):
                    retired = strict_json(directory / 'record-0.retired.json')
                    print(f"Public ASTC block modes retired in {retired['serviceCycles']} service cycles.")
            if fragment_buffers:
                if robust_fragment:
                    label = 'fragment combined store' if stores else 'fragment image' if fragment_images else 'short SSBO'
                    confirmation = f'Robust GLES 3.2 {label} readback passed.'
                else:
                    label = ('combined store' if stores else 'combined output' if combined else
                             'image' if fragment_images else 'SSBO and counter')
                    confirmation = f'Default GLES 3.1 fragment {label} readback passed.'
                require(confirmation in
                        (directory / 'bridge.log').read_text().splitlines(),
                        'Mesa did not confirm fragment color and resource readback')
            if typed_mrt is not None:
                label = 'Gallium typed RGB' if typed_mrt == 'rgb' else f'GLES typed MRT {typed_mrt}'
                confirmation = f'{label} passed device readback.'
                require(confirmation in (directory / 'bridge.log').read_text().splitlines(),
                        'typed MRT producer did not confirm all four readbacks')
            if args.gallium_resolve:
                confirmation = f'Gallium {args.gallium_resolve} resolve retired with observed GPU mapping cleanup.'
                require(confirmation in (directory / 'bridge.log').read_text().splitlines(),
                        'Gallium producer did not confirm resolve retirement')
            elif continued and not dual_stage_msaa:
                if depth_texture:
                    target = '1D' if depth_rows == 1 else '2D'
                    if shadow_compare == 'none':
                        depth_case = f'OpenGL {target} D{depth_bits} draw and linear filtering'
                    elif args.depth_texture_target or args.depth_texture_bits or args.shadow_compare or legacy_clamp:
                        wrap = ' with GL_CLAMP' if legacy_clamp else ''
                        origin = ' through default Mesa' if default_shadow else ''
                        api = 'OpenGL ES 3.1' if args.gles_depth_texture else 'OpenGL'
                        depth_case = (f'{api} {target} D{depth_bits} draw and API {shadow_compare.upper()} '
                                      f'comparison{wrap}{origin}')
                    else:
                        depth_case = 'OpenGL D16 draw and Gallium comparison'
                    confirmation = depth_case + ' completed with device readback.'
                elif indexed_blend:
                    depth_format = 'D32FS8' if depth_bits == 32 else 'D24S8'
                    confirmation = (f'Default OpenGL {args.samples or 4}x indexed blending with {depth_format} '
                                    'completed with device replay.')
                elif advanced_blend:
                    format_name = 'sRGB' if args.public_gles_advanced_blend == 'srgb' else 'RGBA32F'
                    confirmation = f'Default OpenGL ES advanced blend Multiply with {format_name} completed with device readback.'
                elif rendered_msaa:
                    confirmation = f'Gallium {args.samples}x layered draws retired with observed GPU mapping cleanup.'
                elif rendered_cube:
                    confirmation = 'Gallium cube-array face draw and sampling retired with observed GPU mapping cleanup.'
                else:
                    api = 'OpenGL ES' if gles_sample_rate or public_multisample == 'polygon-offset' or dither_test else 'OpenGL'
                    confirmation = f'Public {api} {args.samples or 4}x draw and resolve completed with device readback.'
                require(confirmation in (directory / 'bridge.log').read_text(),
                        'OpenGL producer did not confirm device replay')
    except BaseException:
        if bridge is not None and bridge.poll() is None:
            try:
                atomic(directory / 'error', b'sample controller failed; no cleanup authorization\n')
            except (OSError, ValueError):
                pass
        for name in ('probe.log', 'bridge.log', 'execution.log'):
            path = directory / name
            if path.exists():
                print(path.read_text(errors='replace')[-10000:], end='')
        raise
    finally:
        finish_replay(directory, running, bridge, args.bridge_container_name, locks, previous)


def finish_replay(directory, running, bridge, container, locks, previous):
    # Release IPC files only after both process groups and the named
    # container have stopped. A failed cleanup must leave inputs intact.
    try:
        try:
            stop_group(running)
        finally:
            try:
                stop_group(bridge)
            finally:
                if container:
                    remove_container(container)
    except CleanupIncomplete:
        print('Preserved inputs for a possibly active consumer: ' + str(directory))
        raise
    else:
        shutil.rmtree(directory)
    finally:
        try:
            for lock in locks:
                lock.close()
        finally:
            signal.signal(signal.SIGTERM, previous)


def verify_cancelled_geometry(before, after):
    require(before.ranges == after.ranges, 'cancelled geometry changed the allocation map')
    for address, end, _ in before.ranges:
        require(before.read(address, end - address) == after.read(address, end - address),
                'cancelled geometry changed protected memory')


def check_timeout_peer(packet, memory, context, satp, writable):
    require(len(packet) == 24 and packet[:8] == b'OGJVM001', 'invalid timeout peer packet')
    owner, peer, active, idle = struct.unpack_from('<4I', packet, 8)
    root = (idle & 0x3fffff) << 12
    asid = (idle >> 22) & 511
    require(owner == context and peer and peer != owner and active == satp and
            idle & 0x80000000 and asid and asid != (active >> 22) & 511 and
            root != (active & 0x3fffff) << 12 and root + 4096 <= 1 << 32,
            'timeout peer context or SATP is not isolated')
    require(any(start == root and end == root + 4096 for start, end, _ in memory.ranges) and
            all(end <= root or start >= root + 4096 for start, end in writable) and
            memory.read(root, 4096) == bytes(4096), 'timeout peer lacks an isolated empty root')
    # A separate allocation can still be named by a read-only leaf in the
    # active VM. Check all mappings before allowing the peer shootdown.
    active_root = (active & 0x3fffff) << 12
    for link, in struct.iter_unpack('<I', memory.read(active_root, 4096)):
        if not link & 1:
            continue
        table = (link >> 10) << 12
        require(link & 15 == 1 and table != root, 'timeout peer aliases an active page table')
        for leaf, in struct.iter_unpack('<I', memory.read(table, 4096)):
            require(not leaf & 1 or leaf >> 10 != root >> 12, 'active mapping aliases timeout peer')


PATCH_FETCHES = {'vs': 0, 'tcs': 1, 'tes': 2, 'gs': 3}
SELECTOR_STAGES = {'tcs': 4, 'tes': 5, 'gs': 3}


def run_public_geometry_live(args, es32=False, fault=None, *, uniforms=None, capacity=None):
    """Public-entrypoint GS draw replay through the joint exchange.

    The producer uses the default ES 3.1 or opt-in ES 3.2 context. Its modelled
    kernel session exports the joint submission. This controller runs the
    shared Verilator executor in joint-geometry mode, verifies the
    protected submission graph and multisample targets, and drives the
    oracle/final cleanup handshake.
    """
    from native_public_geometry_oracle import public_patch, verify_public_patch_images
    from native_joint_geometry_live_oracle import (FRAGMENT_READ_FAULT, FRAGMENT_FETCH_FAULT, VERTEX_READ_FAULT, capture, cleanup_checked, physical,
                                                    profile_words, receipt_words, retired_receipt)
    from native_joint_geometry_mesa_oracle import mesa_records, verify_geometry_continuation, verify_mesa_images
    from native_sample_graphics_controller import wait_cleanup
    from qualify_native_joint_geometry_live import (VERILATOR_LOCK, check_inputs, digest as joint_digest,
                                                    exchange_read_cancel, observe_es32_capabilities, observe_graphics_capabilities,
                                                    verilator_qualification)
    require(0 < args.timeout <= 86400, 'timeout must be 1..86400 seconds')
    executor = regular(args.executor.absolute())
    qualification = regular(args.executor_qualification.absolute())
    joint_rtl = getattr(args, 'joint_verilator_rtl', None)
    require(joint_rtl is not None, 'geometry draw replay requires the shared Verilator RTL')
    joint_rtl = joint_rtl.resolve(strict=True)
    require(qualification == qualification.parent.resolve(strict=True) / 'executor.json',
            'wrong shared Verilator qualification')
    fetch_stage = next((index for name, index in PATCH_FETCHES.items() if fault == f'{name}-fetch'), None)
    if fetch_stage is not None:
        # The private capture describes the GNZ3 fault class. The physical
        # entry line distinguishes shader fetches within the class.
        fault = 'vertex' if fetch_stage == 0 else 'patch-fetch'
    patch_fetch = fault == 'patch-fetch' and fetch_stage is not None
    require(fault is None or (es32 and (patch_fetch or fault in (
            'admin', 'watchdog', 'scheduler', 'vertex', 'fragment-fetch', 'fragment-ubo', 'ubo', *SELECTOR_STAGES))),
            'invalid GLES geometry fault mode')
    require(uniforms is None or (es32 and fault is None and uniforms in ('index', 'range', 'box')),
            'invalid indexed UBO replay')
    require(capacity is None or (es32 and fault is None and uniforms is None and capacity in ('distinct', 'shared')),
            'invalid joint capacity replay')
    selector_stage = SELECTOR_STAGES.get(fault)
    ubo_fault = fault == 'ubo' or selector_stage is not None
    ranged = uniforms == 'range' or ubo_fault
    fragment_fetch = fault == 'fragment-fetch'
    fragment_ubo = fault == 'fragment-ubo'
    recovery = fetch_stage is not None or fault == 'vertex' or fragment_ubo or fragment_fetch or ubo_fault
    count = 2 if recovery or uniforms else 1
    timed_out = fault in ('watchdog', 'scheduler')
    cancel = fault == 'admin' or timed_out
    hold_stage = getattr(args, 'hold_patch_fetch', None)
    if hold_stage:
        require(cancel, 'shader response hold requires cancellation')
        fetch_stage = 4 if hold_stage == 'fs' else PATCH_FETCHES[hold_stage]
    robust = recovery or uniforms is not None or fault == 'scheduler'
    generation = strict_json(regular(qualification.parent / 'generation.json'))
    bounds = generation.get('resource_bounds', False)
    require(not (robust or capacity) or bounds is True, 'selected geometry replay requires combined bounds')
    owner_profile = SAMPLE_JOINT_RESOURCE_PROFILE if bounds else SAMPLE_JOINT_GEOMETRY_PROFILE
    selected, identities, advanced_blend, sample_transport = verilator_qualification(
        qualification.parent, joint_rtl, ordered_dither=bounds, fragment_buffers=bounds, resource_bounds=bounds)
    require(selected == executor and sample_transport,
            'geometry draw replay requires the exact shared sample and joint geometry executor')
    command = strict_json(regular(args.bridge_command))
    require(type(command) is list and command and all(type(x) is str and x for x in command) and
            any('{ipc}' in x for x in command), 'bridge command must consume exact active IPC directory')
    docker = Path(command[0]).name == 'docker'
    require(not docker or (args.bridge_container_name and
            re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_-]*', args.bridge_container_name) and
            len(command) > 3 and command[1] == 'run' and command.count('--name') == 1 and
            not any(x.startswith('--name=') for x in command) and
            command.index('--name') + 1 < len(command) and
            command[command.index('--name') + 1] == args.bridge_container_name),
            'Docker bridge requires one exact owned container name')
    require(not args.bridge_container_name or docker, 'container cleanup requires direct Docker bridge argv')
    if docker:
        command[2:2] = ['--env', 'OPENGPU_NATIVE_HOST_TIMEOUT']
    gpu = next(p for p in (ROOT, *ROOT.parents) if (p / '.git').is_dir())
    parent = gpu / '.artifacts'; parent.mkdir(exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix='ns', dir=parent))
    joint = directory / 'joint'; session = joint / 'session'; results = joint / 'results'
    env = dict(os.environ, TMPDIR=str(directory), OPENGPU_NATIVE_HOST_TIMEOUT=str(args.timeout),
               PYTHONDONTWRITEBYTECODE='1')
    bridge = running = None
    lock = None

    def terminate(_signal, _frame):
        raise KeyboardInterrupt('geometry draw terminated')

    previous = signal.signal(signal.SIGTERM, terminate)
    try:
        session.mkdir(parents=True)  # the executor creates the results directory itself
        lock = regular(qualification.parent / VERILATOR_LOCK).open('rb')
        fcntl.flock(lock, fcntl.LOCK_SH | fcntl.LOCK_NB)
        check_inputs(identities)
        with (directory / 'probe.log').open('w') as log:
            subprocess.run([executor, '--probe-joint-geometry-profile', directory / 'joint-probe.json'],
                           env=env, stdout=log, stderr=subprocess.STDOUT, timeout=args.timeout, check=True)
            subprocess.run([executor, '--probe-sample-profile', directory / 'sample-probe.json'],
                           env=env, stdout=log, stderr=subprocess.STDOUT, timeout=args.timeout, check=True)
        discovery = profile_words(strict_json(directory / 'joint-probe.json'), pixel_mask=True,
                                  checked_textures=True, advanced_blend=advanced_blend,
                                  sample_transport=sample_transport, ordered_dither=bounds,
                                  fragment_buffers=bounds, resource_bounds=bounds)
        atomic(joint / 'profile.bin', discovery.packet())
        joint_profile = strict_json(regular(qualification.parent / 'profile.json'))
        packet = bridge_profile_bytes(strict_json(directory / 'sample-probe.json'),
                                      owner_profile=owner_profile, joint_profile=joint_profile)
        packet += observe_graphics_capabilities(qualification.parent, directory, identities,
                                                kind='fixed-depth-filtering')
        if es32:
            packet += observe_es32_capabilities(qualification.parent, directory, identities)
            packet += observe_graphics_capabilities(qualification.parent, directory, identities, kind='raster')
        atomic(directory / 'profile.bin', packet)
        identities[directory / 'profile.bin'] = joint_digest(directory / 'profile.bin')
        check_inputs(identities)
        with (directory / 'bridge.log').open('w') as log, (directory / 'execution.log').open('w') as output:
            bridge = subprocess.Popen([x.replace('{ipc}', str(directory)) for x in command],
                                      env=env, stdout=log, stderr=subprocess.STDOUT,
                                      start_new_session=True)
            prior = None
            for index in range(count):
                stem = f'record-{index}'
                memory = results / (stem + '.before.memory') if index else session / 'union.memory'
                layout = session / ('retry-inputs.json' if index else 'original-inputs.json')
                packet = session / (stem + '.capture')
                code_paths = [session / f'{stem}-stage-{stage}.words' for stage in range(5)]
                inputs = [packet, layout, memory, *code_paths]
                if index:
                    upload = session / (stem + '.append.memory')
                    mappings = session / (stem + '.append.ptes')
                    inputs.extend((upload, mappings))
                for path in inputs:
                    wait_file(path, bridge, running, args.timeout)
                    identities[path] = joint_digest(path)
                code = [path.read_bytes() for path in code_paths]
                if capacity:
                    print(f'Public {capacity} VS/TCS/TES/GS/FS words: ' +
                          '/'.join(str(len(program) // 4) for program in code), flush=True)
                description = strict_json(layout)
                blocks = description.pop('uniformBlocks', None) if capacity else None
                textures = description.pop('textureAllocations', None) if capacity else None
                check_vertex = robust or cancel or capacity is not None
                allocation = description.pop('vertexAllocation', None) if check_vertex else None
                require(not check_vertex or allocation is not None, 'missing original vertex allocation')
                uniform_source = description.pop('uniformAllocation', None) if ranged or fragment_ubo else None
                require(not (ranged or fragment_ubo) or uniform_source is not None, 'missing original ranged uniform allocation')
                inject = recovery and index == 0
                fault_mode = (FRAGMENT_READ_FAULT if fragment_ubo else FRAGMENT_FETCH_FAULT if fragment_fetch
                              else 'read-fault' if ubo_fault or patch_fetch else VERTEX_READ_FAULT)
                case = 'cancel' if cancel else fault_mode if inject else 'normal'
                with SparseMemory(memory) as initial:
                    context, (row,) = mesa_records(description, initial, pixel_mask=True,
                                                   ordinary_domain=1, ordinary_retry=bool(index))
                    command_id, regs, writable, write_fault = capture(packet.read_bytes(), discovery.discovery,
                                                                      context, row, mode=case)
                    require(not write_fault, 'geometry draw unexpectedly requested a write fault')
                    satp = regs[0x14c]
                    selector = 1 if ranged or uniforms == 'box' else 1 - index if uniforms else None
                    vertex, target = public_patch(initial, regs, context, row, code, writable, allocation,
                                                 bounded=robust, capacity=capacity, blocks=blocks, textures=textures,
                                                 selector=selector, uniform_source=uniform_source,
                                                 full_range=ubo_fault, selector_stage=selector_stage,
                                                 fetch_stage=4 if fragment_fetch else fetch_stage, fragment_ubo=fragment_ubo)
                    fault_line = (vertex if fault == 'vertex' and fetch_stage is None else target) if inject else 0
                    require(not inject or fault_line, 'missing physical patch fault target')
                    sources = (context, satp, vertex, code, uniform_source)
                    if index:
                        require(sources == original and command_id != first_command,
                                'redraw replaced the context, page tables, inputs or programs, or reused the command')
                        with SparseMemory(result) as old, SparseMemory(upload) as added:
                            verify_geometry_continuation(old, added, initial, mappings.read_bytes(), satp)
                    else:
                        original = sources
                        first_command = command_id
                        mode = ('--active-joint-geometry-continuation' if count == 2 else
                                '--active-joint-geometry-owner-series')
                        if cancel:
                            peer = regular(session / 'timeout-peer.vm')
                            identities[peer] = joint_digest(peer)
                            check_timeout_peer(peer.read_bytes(), initial, context, satp, writable)
                            # Both administrative and scheduler aborts mask IRQs and
                            # poll completion before reset. Only the watchdog skips this.
                            mode = ('--active-joint-geometry-timeout-peer' if fault == 'watchdog' else
                                    '--active-joint-geometry-scheduler-peer')
                        running = subprocess.Popen([executor, mode, str(memory), str(results), str(session), str(count)],
                                                   stdout=output, stderr=subprocess.STDOUT, env=env,
                                                   start_new_session=True)
                    result = results / (stem + '.memory')
                    if cancel:
                        line = target if hold_stage else physical(initial, satp, regs[0xf4], 64, 3)
                        require(line, 'missing selected reset response')

                        def verify_reset(before, after):
                            if hold_stage:
                                # Shader fetches follow writes to private workspace.
                                # Preserve all four original images and every byte
                                # outside the kernel-authorized writable ranges.
                                verify_mesa_images(before, after, (row,), row, writable, mode='cancel')
                            else:
                                verify_cancelled_geometry(before, after)

                        exchange_read_cancel(session, bridge, running, args.timeout, identities, command=command_id,
                                             index=index, satp=satp, read_line=line, previous=memory,
                                             result=result, verify=verify_reset)
                        continue
                    if inject:
                        plan = session / (stem + '.uniform-fault.plan')
                        atomic(plan, b'OGJFP001' + struct.pack('<Q', fault_line))
                        identities[plan] = joint_digest(plan)
                    held_path = session / (stem + '.held.json')
                    wait_file(held_path, bridge, running, args.timeout)
                    held = receipt_words(strict_json(held_path), 'held', command_id, context, row,
                                         mode=case, read_fault_line=fault_line)
                    check_inputs(identities)
                    atomic(session / (stem + '.held.response'), b'OGJH0001' + held)
                    retired_path = session / (stem + '.retired.json')
                    wait_file(retired_path, bridge, running, args.timeout)
                    retired = strict_json(retired_path)
                    response = retired_receipt(retired, held, command_id, context, row, mode=case,
                                               read_fault_line=fault_line, companion_pending=False)
                    wait_file(result, bridge, running, args.timeout)
                    identities[result] = joint_digest(result)
                    with SparseMemory(result) as after:
                        verify_public_patch_images(initial, after, row, writable,
                                                   rendered=uniforms is not None or bool(index) or capacity is not None,
                                                   capacity=capacity,
                                                   fragment_ubo=fragment_ubo, shifted=(uniforms in ('index', 'range') or ubo_fault) and index == 1,
                                                   previous=prior)
                    check_inputs(identities)
                    atomic(session / (stem + '.retired.response'), response)
                    print(f'Public patch {index} ({case}) retired in {retired["serviceCycles"]} service cycles',
                          flush=True)
                    prior = row
            atomic(session / 'oracle-authorized.response', b'OGJBA001' + struct.pack('<I', count))
            wait_cleanup(session / 'cleanup.json', bridge, running, args.timeout)
            cleanup_checked(strict_json(session / 'cleanup.json'), count)
            require(running.wait(timeout=args.timeout) == 0, 'DUT rejected geometry context cleanup')
            check_inputs(identities)
            atomic(session / 'final-authorized.response', b'OGJOK001' + struct.pack('<I', count))
            require(bridge.wait(timeout=args.timeout) == 0, 'producer rejected final release')
        confirmation = {
            'ubo': 'Robust GLES 3.2 joint UBO fault and healthy redraw completed without reset.',
            'patch-fetch': 'Robust GLES 3.2 patch fetch fault and healthy redraw completed without reset.',
            'fragment-fetch': 'Robust GLES 3.2 fragment fetch fault and healthy redraw completed without reset.',
            'fragment-ubo': 'Robust GLES 3.2 fragment UBO fault and healthy redraw completed without reset.',
            'vertex': 'Robust GLES 3.2 vertex fault and healthy redraw completed without reset.',
            'scheduler': 'OpenGL ES 3.2 delivered the innocent reset before the guilty scheduler timeout.',
            'watchdog': 'OpenGL ES 3.2 delivered one guilty and one innocent reset after the timeout.',
            'admin': 'OpenGL ES 3.2 delivered the administrative reset once to each context.',
            None: ('GLES 3.2 joint capacity draw completed with device readback.' if capacity else
                   'GLES 3.2 joint uniform range and redraw passed.' if ranged else
                   'GLES 3.2 primitive bounding box and redraw passed.' if uniforms == 'box' else
                   'GLES 3.2 joint uniform selection and redraw passed.' if uniforms else
                   f'OpenGL ES 3.{2 if es32 else 1} geometry draw completed with device readback.'),
        }['ubo' if ubo_fault else fault]
        require(confirmation in (directory / 'bridge.log').read_text(), 'missing public GL completion or reset status')
    except BaseException:
        for name in ('probe.log', 'bridge.log', 'execution.log'):
            path = directory / name
            if path.is_file():
                print(path.read_text(errors='replace')[-10000:], end='')
        raise
    finally:
        locks = [lock] if lock is not None else []
        finish_replay(directory, running, bridge, args.bridge_container_name, locks, previous)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--executor', type=Path, required=True)
    parser.add_argument('--executor-qualification', type=Path, required=True)
    parser.add_argument('--executor-checker', type=Path)
    parser.add_argument('--executor-checker-python', type=Path)
    parser.add_argument('--joint-verilator-rtl', type=Path,
                        help='use shared GSS6 and joint geometry discovery for the original producer')
    parser.add_argument('--bridge-command', type=Path, required=True, help='argv JSON, {ipc} placeholder, no shell')
    parser.add_argument('--bridge-container-name', help='exact owned Docker --name; exit is proved before deleting IPC')
    parser.add_argument('--program', help='original OGNSF file; may contain {ipc} for a live compiler')
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--case', choices=CASES)
    mode.add_argument('--gallium-resolve', nargs='?', const='rgba8', choices=GALLIUM_RESOLVE_CASES,
                      help='replay a clipped Gallium resolve (default: rgba8)')
    mode.add_argument('--gallium-draw', action='store_true', help='replay an ordinary indexed 4x alpha-to-coverage draw')
    mode.add_argument('--gallium-draw-mask', action='store_true',
                      help='replay an indexed 4x draw that stores the pre-shader sample mask')
    mode.add_argument('--gallium-draw-pixel-mask', action='store_true',
                      help='replay an indexed 4x draw with pixel-rate shader sample mask output')
    mode.add_argument('--gallium-draw-discard', action='store_true',
                      help='replay an indexed 4x draw with sample discard, coverage, mask and depth')
    mode.add_argument('--gallium-extended-multiply', action='store_true',
                      help='replay signed and unsigned extended multiplication from the original fragment shader')
    mode.add_argument('--gallium-half-packing', action='store_true',
                      help='replay packHalf2x16 and unpackHalf2x16 from the original fragment shader')
    mode.add_argument('--gallium-normalized-packing', nargs=2, metavar=('STAGE', 'CASE'),
                      help='replay vertex or fragment normalized packing builtins from original ESSL')
    mode.add_argument('--gallium-integer-arithmetic', nargs=2, metavar=('STAGE', 'CASE'),
                      help='replay vertex or fragment integer arithmetic on the resource model')
    mode.add_argument('--gallium-integer-bitfields', nargs=2, metavar=('STAGE', 'CASE'),
                      help='replay vertex or fragment bitfield builtins from original ESSL')
    mode.add_argument('--gallium-sample-qualifiers', action='store_true',
                      help='replay an indexed draw with center, centroid and sample interpolation')
    mode.add_argument('--gallium-screen-linear', action='store_true',
                      help='replay a clipped draw with screen-linear and perspective interpolation')
    mode.add_argument('--public-gl-vertex-capacity', action='store_true',
                      help='replay the original GLES draw using all sixteen vertex attributes and bindings')
    mode.add_argument('--public-gl-draw-buffers', action='store_true',
                      help='replay a GLES draw using four color attachments and sixteen vertex bindings')
    mode.add_argument('--public-gl-varying-capacity', action='store_true',
                      help='replay sixteen perspective-interpolated GLES varyings into four color attachments')
    mode.add_argument('--public-gl-default-uniform-capacity', action='store_true',
                      help='replay both full GLES default uniform arrays through the protected draw')
    mode.add_argument('--public-gl-uniform-block-capacity', action='store_true',
                      help='replay all twenty-four OpenGL uniform blocks through the protected draw')
    mode.add_argument('--public-gl-instancing', choices=('arrays', 'elements', 'client-elements'),
                      help='replay four GLES instances using the selected public draw path')
    mode.add_argument('--public-gl-mixed-framebuffer', action='store_true',
                      help='replay four different renderbuffer dimensions in one OpenGL draw')
    mode.add_argument('--public-gles-typed-mrt', type=int, choices=range(len(TYPED_MRT_GROUPS)),
                      help='check a scissored draw to four typed GLES attachments')
    mode.add_argument('--gallium-typed-rgb', action='store_true',
                      help='check a scissored draw to unpadded RGB8, RGB16F and RGB32F attachments')
    mode.add_argument('--public-gl-multisample', action='store_const', const='coverage',
                      help='replay an original 4x OpenGL draw and resolve in the same protected context')
    mode.add_argument('--public-gles-multisample-dither', dest='public_gl_multisample', choices=DITHER_CASES,
                      help='replay the 4x GLES dither and coverage draw on the shared GSS7/GJP6 model')
    mode.add_argument('--public-gl-multisample-stencil', dest='public_gl_multisample',
                      action='store_const', const='stencil',
                      help='replay the 4x OpenGL draw and resolve with independent front and back stencil state')
    mode.add_argument('--public-gl-multisample-center', dest='public_gl_multisample',
                      action='store_const', const='center',
                      help='replay OpenGL center rasterization into 2x or 4x attachments and resolve them')
    mode.add_argument('--public-gl-multisample-polygon-offset', dest='public_gl_multisample',
                      action='store_const', const='polygon-offset',
                      help='replay GLES 2x or 4x polygon-offset depth testing and resolve the attachments')
    mode.add_argument('--public-gl-multisample-textures', dest='public_gl_multisample',
                      action='store_const', const='textures',
                      help='replay a 4x OpenGL draw using the original color and depth textures')
    mode.add_argument('--public-gl-sample-rate', action='store_const', const='desktop',
                      help='replay OpenGL sample shading and shader sample I/O')
    mode.add_argument('--public-gles-sample-rate', dest='public_gl_sample_rate', action='store_const', const='gles',
                      help='replay default OpenGL ES sample shading using the shared Verilator model')
    mode.add_argument('--public-gles-sample-interpolation', dest='public_gl_sample_rate', action='store_const',
                      const='gles-interpolation', help='replay public OpenGL ES explicit and implicit interpolation')
    mode.add_argument('--public-gles-sample-minimum', choices=('zero', 'half'),
                      help='replay a 4x GLES shader without sample builtins at a minimum of 0 or 0.5')
    mode.add_argument('--public-gl-depth-texture', action='store_true',
                      help='draw into a depth texture mip with OpenGL and replay sampling')
    mode.add_argument('--public-gl-indexed-blend', choices=('d24s8', 'd32fs8'),
                      help='replay two public OpenGL draws with four independent blend states and shared attachments')
    mode.add_argument('--public-gles-advanced-blend', choices=('rgba32f', 'srgb'),
                      help='replay public OpenGL ES advanced Multiply through a framebuffer barrier')
    mode.add_argument('--public-gl-attachmentless', action='store_true',
                      help='replay an original attachmentless draw inside a counted query')
    mode.add_argument('--public-gles-stencil-texture', dest='public_gles_textures', action='store_const',
                      const='standalone stencil texture', help='verify original GLES standalone stencil texture and readback')
    mode.add_argument('--public-gles-stencil-clear', dest='public_gles_textures', action='store_const',
                      const='standalone stencil clear', help='verify a scissored stencil clear followed by texture readback')
    mode.add_argument('--public-gles-stencil-array', dest='public_gles_textures', action='store_const',
                      const='standalone stencil array', help='verify both layers of a GLES stencil texture array')
    mode.add_argument('--public-gles-stencil-raster', dest='public_gles_textures', action='store_const',
                      const='standalone stencil raster', help='verify masked stencil writes to a GLES texture attachment')
    mode.add_argument('--public-gles-border-textures', dest='public_gles_textures', action='store_const',
                      const='border textures',
                      help='replay normalized and unsigned integer OpenGL ES border textures')
    mode.add_argument('--public-gl-multisample-texture-fetch', dest='public_gles_textures', action='store_const',
                      const='multisample texture fetch', help='replay reads from public 2D and array multisample textures')
    mode.add_argument('--public-gl-combined-textures', dest='public_gles_textures', action='store_const',
                      const='combined texture targets', help='replay public cube arrays, multisample arrays and border gather together')
    mode.add_argument('--public-gles31-sampler-array', dest='public_gles_textures', action='store_const',
                      const='3.1 dynamic sampler array',
                      help='replay a dynamically indexed public GLES 3.1 sampler array')
    mode.add_argument('--public-gles32-robust-combined-stores', action='store_true',
                      help='verify indexed stores to four differently bounded SSBOs alongside images and MRT')
    mode.add_argument('--public-gles31-combined-stores', action='store_true',
                      help='check per-block atomic old values and indexed stores with image and MRT output')
    mode.add_argument('--public-gles31-combined-outputs', action='store_true',
                      help='check four integer outputs with four image views and four SSBOs')
    mode.add_argument('--public-gles31-fragment-images', action='store_true',
                      help='replay loads and stores at mip level one across four fragment image units')
    mode.add_argument('--public-gles32-robust-image-float-exchange', action='store_true',
                      help='check R32F image exchange old bits, bounds and contention')
    mode.add_argument('--public-gles32-robust-image-signed-atomics', action='store_true',
                      help='check signed R32I image atomics, bounds and contention')
    mode.add_argument('--public-gles32-robust-image-atomics', action='store_true',
                      help='check R32UI atomic adds and both missed addresses')
    mode.add_argument('--public-gles32-robust-image-cube', action='store_true',
                      help='check cube faces, invalid face aliases and mip dimensions')
    mode.add_argument('--public-gles32-robust-image-depth', action='store_true',
                      help='check both Z boundaries at a reduced 3D mip depth')
    mode.add_argument('--public-gles32-robust-image-layers', action='store_true',
                      help='check both array layer boundaries and the selected mip dimensions')
    mode.add_argument('--public-gles32-robust-fragment-images', action='store_true',
                      help='check all four level-one image edges and both neighboring mips in a robust context')
    mode.add_argument('--public-gles32-robust-fragment-buffers', action='store_true',
                      help='verify bounded fragment stores through a robust GLES 3.2 context')
    mode.add_argument('--public-gles31-fragment-buffers', action='store_true',
                      help='replay fragment SSBO and hardware counter operations on a buffer-enabled GSS7 host')
    mode.add_argument('--public-gles31-runtime-gather', dest='public_gles_textures', action='store_const',
                      const='3.1 runtime gather offsets',
                      help='replay runtime and independent public GLES 3.1 gather offsets')
    mode.add_argument('--public-gles31-multisample-texture-fetch', dest='public_gles_textures',
                      action='store_const', const='3.1 multisample texture fetch',
                      help='replay a public GLES 3.1 sampler2DMS multisample texture fetch')
    mode.add_argument('--public-gles31-cube-texture-fetch', dest='public_gles_textures',
                      action='store_const', const='3.1 cube texture fetch',
                      help='replay a public GLES 3.1 samplerCube texture fetch')
    mode.add_argument('--public-gles31-cube-array-texture-fetch', dest='public_gles_textures',
                      action='store_const', const='3.1 cube array texture fetch',
                      help='replay a public GLES 3.1 samplerCubeArray texture fetch')
    mode.add_argument('--public-gles31-scissor-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 scissor draw',
                      help='replay a public GLES 3.1 scissored draw')
    mode.add_argument('--public-gles31-scissor-clamp-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 scissor-clamp draw',
                      help='replay a public GLES 3.1 clamped scissor draw')
    mode.add_argument('--public-gles31-scissor-empty-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 scissor-empty draw',
                      help='replay a public GLES 3.1 empty scissor draw')
    mode.add_argument('--public-gles31-scissor-outside-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 scissor-outside draw',
                      help='replay a public GLES 3.1 outside scissor draw')
    mode.add_argument('--public-gles31-scissor-negative-origin-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 scissor-negative-origin draw',
                      help='replay a public GLES 3.1 negative-origin scissor draw')
    mode.add_argument('--public-gles31-viewport-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 viewport draw',
                      help='replay a public GLES 3.1 viewport-offset draw')
    mode.add_argument('--public-gles31-viewport-negative-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 viewport-negative draw',
                      help='replay a public GLES 3.1 negative-origin viewport draw')
    mode.add_argument('--public-gles31-viewport-boundary-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 viewport-boundary draw',
                      help='replay a public GLES 3.1 maximum-origin viewport boundary draw')
    mode.add_argument('--public-gles31-viewport-min-origin-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 viewport-min-origin draw',
                      help='replay a public GLES 3.1 minimum-origin viewport boundary draw')
    mode.add_argument('--public-gles31-viewport-clamp-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 viewport-clamp draw',
                      help='replay a public GLES 3.1 oversized viewport-clamp draw')
    mode.add_argument('--public-gles31-line-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 line draw',
                      help='replay a public GLES 3.1 line draw')
    mode.add_argument('--public-gles31-line-endpoint-precision-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 line-endpoint-precision draw',
                      help='replay a public GLES 3.1 line endpoint precision draw')
    mode.add_argument('--public-gles31-wide-line-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 wide-line draw',
                      help='replay a public GLES 3.1 wide-line draw')
    mode.add_argument('--public-gles31-wide-line-max-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 wide-line-max draw',
                      help='replay a public GLES 3.1 maximum-width line draw')
    mode.add_argument('--public-gles31-invalid-line-width-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 invalid-line-width draw',
                      help='replay a public GLES 3.1 invalid line-width rejection draw')
    mode.add_argument('--public-gles31-polygon-offset-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 polygon-offset draw',
                      help='replay a public GLES 3.1 polygon-offset draw')
    mode.add_argument('--public-gles31-polygon-offset-equal-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 polygon-offset-equal draw',
                      help='replay a public GLES 3.1 equal-depth polygon-offset draw')
    mode.add_argument('--public-gles31-polygon-offset-subunit-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 polygon-offset-subunit draw',
                      help='replay a public GLES 3.1 subunit polygon-offset precision draw')
    mode.add_argument('--public-gles31-polygon-offset-factor-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 polygon-offset-factor draw',
                      help='replay a public GLES 3.1 factor-only polygon-offset draw')
    mode.add_argument('--public-gles31-polygon-offset-units-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 polygon-offset-units draw',
                      help='replay a public GLES 3.1 units-only polygon-offset draw')
    mode.add_argument('--public-gles31-polygon-offset-stencil-only-bypass-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 polygon-offset-stencil-only-bypass draw',
                      help='replay a public GLES 3.1 stencil-only polygon-offset bypass draw')
    mode.add_argument('--public-gles31-d32f-polygon-offset-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 d32f-polygon-offset draw',
                      help='replay a public GLES 3.1 D32F polygon-offset draw')
    mode.add_argument('--public-gles31-polygon-offset-point-bypass-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 polygon-offset-point-bypass draw',
                      help='replay a public GLES 3.1 point polygon-offset bypass draw')
    mode.add_argument('--public-gles31-polygon-offset-line-bypass-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 polygon-offset-line-bypass draw',
                      help='replay a public GLES 3.1 line polygon-offset bypass draw')
    mode.add_argument('--public-gles31-polygon-offset-no-depth-bypass-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 polygon-offset-no-depth-bypass draw',
                      help='replay a public GLES 3.1 no-depth polygon-offset bypass draw')
    mode.add_argument('--public-gles31-polygon-offset-frag-depth-bypass-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 polygon-offset-frag-depth-bypass draw',
                      help='replay a public GLES 3.1 shader-depth polygon-offset bypass draw')
    mode.add_argument('--public-gles31-polygon-offset-positive-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 polygon-offset-positive draw',
                      help='replay a public GLES 3.1 positive polygon-offset draw')
    mode.add_argument('--public-gles31-polygon-offset-slope-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 polygon-offset-slope draw',
                      help='replay a public GLES 3.1 slope-only polygon-offset draw')
    mode.add_argument('--public-gles31-base-vertex-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 base-vertex draw',
                      help='replay a public GLES 3.1 base-vertex draw')
    mode.add_argument('--public-gles31-restart-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 restart draw',
                      help='replay a public GLES 3.1 primitive-restart draw')
    mode.add_argument('--public-gles31-ubyte-restart-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 ubyte-restart draw',
                      help='replay a public GLES 3.1 ubyte primitive-restart draw')
    mode.add_argument('--public-gles31-ubyte-restart-offset-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 ubyte-restart-offset draw',
                      help='replay a public GLES 3.1 ubyte primitive-restart offset draw')
    mode.add_argument('--public-gles31-instanced-restart-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 instanced-restart draw',
                      help='replay a public GLES 3.1 instanced ubyte primitive-restart draw')
    mode.add_argument('--public-gles31-uint-restart-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 uint-restart draw',
                      help='replay a public GLES 3.1 uint primitive-restart draw')
    mode.add_argument('--public-gles31-uint-restart-offset-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 uint-restart-offset draw',
                      help='replay a public GLES 3.1 uint restart/offset/base-vertex draw')
    mode.add_argument('--public-gles31-instanced-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 instanced draw',
                      help='replay a public GLES 3.1 instanced draw')
    mode.add_argument('--public-gles31-first-vertex-instanced-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 first-vertex-instanced draw',
                      help='replay a public GLES 3.1 first-vertex instanced draw')
    mode.add_argument('--public-gles31-indexed-instanced-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 indexed-instanced draw',
                      help='replay a public GLES 3.1 indexed instanced draw')
    mode.add_argument('--public-gles31-combined-input-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 combined-input draw',
                      help='replay a public GLES 3.1 combined index, restart and instanced input draw')
    mode.add_argument('--public-gles31-divisor-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 divisor draw',
                      help='replay a public GLES 3.1 divisor-attribute draw')
    mode.add_argument('--public-gles31-depth-range-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 depth-range draw',
                      help='replay a public GLES 3.1 depth-range draw')
    mode.add_argument('--public-gles31-depth-range-reversed-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 depth-range-reversed draw',
                      help='replay a public GLES 3.1 reversed depth-range draw')
    mode.add_argument('--public-gles31-depth-range-clamp-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 depth-range-clamp draw',
                      help='replay a public GLES 3.1 clamped depth-range draw')
    mode.add_argument('--public-gles31-vec3-attribute-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 vec3-attribute draw',
                      help='replay a public GLES 3.1 vec3-attribute draw')
    mode.add_argument('--public-gles31-vec2-attribute-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 vec2-attribute draw',
                      help='replay a public GLES 3.1 vec2-attribute draw')
    mode.add_argument('--public-gles31-uint-index-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 uint-index draw',
                      help='replay a public GLES 3.1 uint-index draw')
    mode.add_argument('--public-gles31-ubyte-index-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 ubyte-index draw',
                      help='replay a public GLES 3.1 ubyte-index draw')
    mode.add_argument('--public-gles31-invalid-index-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 invalid-index-draw draw',
                      help='replay a public GLES 3.1 invalid-index rejection draw')
    mode.add_argument('--public-gles31-invalid-instanced-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 invalid-instanced draw',
                      help='replay a public GLES 3.1 invalid draw offset rejection draw')
    mode.add_argument('--public-gles31-normalized-attribute-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 normalized-attribute draw',
                      help='replay a public GLES 3.1 normalized-attribute draw')
    mode.add_argument('--public-gles31-offset-normalized-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 offset-normalized draw',
                      help='replay a public GLES 3.1 offset and normalized attribute draw')
    mode.add_argument('--public-gles31-normalized-divisor-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 normalized-divisor draw',
                      help='replay a public GLES 3.1 normalized attribute divisor draw')
    mode.add_argument('--public-gles31-mixed-attributes-divisor-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 mixed-attributes-divisor draw',
                      help='replay a public GLES 3.1 mixed-format attributes divisor draw')
    mode.add_argument('--public-gles31-offset-normalized-divisor-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 offset-normalized-divisor draw',
                      help='replay a public GLES 3.1 offset normalized attribute divisor draw')
    mode.add_argument('--public-gles31-divisor2-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 divisor-2 draw',
                      help='replay a public GLES 3.1 divisor-2 draw')
    mode.add_argument('--public-gles31-s8-normalized-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 s8-normalized draw',
                      help='replay a public GLES 3.1 s8-normalized draw')
    mode.add_argument('--public-gles31-f16-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 f16 draw',
                      help='replay a public GLES 3.1 f16 draw')
    mode.add_argument('--public-gles31-s8-raw-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 s8-raw draw',
                      help='replay a public GLES 3.1 s8-raw draw')
    mode.add_argument('--public-gles31-u8-raw-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 u8-raw draw',
                      help='replay a public GLES 3.1 u8-raw draw')
    mode.add_argument('--public-gles31-unorm16-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 unorm16 draw',
                      help='replay a public GLES 3.1 unorm16 draw')
    mode.add_argument('--public-gles31-snorm16-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 snorm16 draw',
                      help='replay a public GLES 3.1 snorm16 draw')
    mode.add_argument('--public-gles31-s16-raw-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 s16-raw draw',
                      help='replay a public GLES 3.1 s16-raw draw')
    mode.add_argument('--public-gles31-u16-raw-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 u16-raw draw',
                      help='replay a public GLES 3.1 u16-raw draw')
    mode.add_argument('--public-gles31-u32-raw-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 u32-raw draw',
                      help='replay a public GLES 3.1 u32-raw draw')
    mode.add_argument('--public-gles31-s32-raw-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 s32-raw draw',
                      help='replay a public GLES 3.1 s32-raw draw')
    mode.add_argument('--public-gles31-unorm32-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 unorm32 draw',
                      help='replay a public GLES 3.1 unorm32 draw')
    mode.add_argument('--public-gles31-snorm32-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 snorm32 draw',
                      help='replay a public GLES 3.1 snorm32 draw')
    mode.add_argument('--public-gles31-unorm2101010-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 unorm2101010 draw',
                      help='replay a public GLES 3.1 unorm2101010 draw')
    mode.add_argument('--public-gles31-uint2101010-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 uint2101010 draw',
                      help='replay a public GLES 3.1 uint2101010 draw')
    mode.add_argument('--public-gles31-fixed16-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 fixed16 draw',
                      help='replay a public GLES 3.1 fixed16 draw')
    mode.add_argument('--public-gles31-mediump-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 mediump draw',
                      help='replay a public GLES 3.1 mediump draw')
    mode.add_argument('--public-gles31-uniform-block-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 uniform-block draw',
                      help='replay a public GLES 3.1 uniform-block draw')
    mode.add_argument('--public-gles31-vertex-uniform-block-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 vertex-uniform-block draw',
                      help='replay a public GLES 3.1 vertex-uniform-block draw')
    for name, width in INDEX_WIDTHS.items():
        mode.add_argument(f'--public-gles31-full-input-{name}-draw', dest='public_gles_textures',
                          action='store_const', const=f'3.1 full-input-{name} draw',
                          help=f'replay all 16 attributes with {8 * width}-bit restart indices and signed base vertex')
    mode.add_argument('--public-gles31-dual-stage-indexed-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 dual-stage-indexed draw',
                      help='replay both stages with independent MRT blending and scissored depth and stencil tests')
    mode.add_argument('--public-gles31-dual-stage-msaa-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 dual-stage-msaa draw',
                      help='replay a 4x full-resource draw with indexed blending and resolve color attachment 1')
    mode.add_argument('--public-gles31-dual-stage-split-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 dual-stage-split draw',
                      help='replay a public GLES 3.1 draw using 32 distinct textures across both stages')
    mode.add_argument('--public-gles31-dual-stage-resources-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 dual-stage-resources draw',
                      help='replay a public GLES 3.1 draw using both stages at their resource limits')
    mode.add_argument('--public-gles31-full-resource-combo-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 full-resource-combo draw',
                      help='replay a public GLES 3.1 combined ordinary-resource draw')
    mode.add_argument('--public-gles31-ubo-alias-limit-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 ubo-alias-limit draw',
                      help='replay a public GLES 3.1 uniform-buffer alias and binding-limit draw')
    mode.add_argument('--public-gles31-edge-tie-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 edge-tie draw',
                      help='replay a public GLES 3.1 edge-tie draw')
    mode.add_argument('--public-gles31-fragcoord-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 fragcoord draw',
                      help='replay a public GLES 3.1 fragcoord draw')
    mode.add_argument('--public-gles31-discard-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 discard draw',
                      help='replay a public GLES 3.1 discard draw')
    mode.add_argument('--public-gles31-projective-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 projective draw',
                      help='check implicit, explicit and gradient LOD after projection')
    mode.add_argument('--public-gles32-srgb-decode-draw', dest='public_gles_textures',
                      action='store_const', const='3.2 sRGB decode draw',
                      help='compare decoded and encoded red with linear alpha over one input')
    mode.add_argument('--public-gles32-cube-array-draw', dest='public_gles_textures',
                      action='store_const', const='3.2 cube-array draw',
                      help='check four cube layers with both OES geometry and cube arrays enabled')
    mode.add_argument('--public-gles32-indexed-blend-draw', dest='public_gles_textures',
                      action='store_const', const='3.2 indexed-blend draw',
                      help='check indexed blend state across EXT, OES and core entry points')
    mode.add_argument('--public-gles32-android-gather-draw', dest='public_gles_textures',
                      action='store_const', const='3.2 Android gather draw',
                      help='check dynamic and independent gather offsets enabled by the Android extension pack')
    mode.add_argument('--public-gles32-typed-blit-draw', dest='public_gles_textures',
                      action='store_const', const='3.2 typed-blit draw',
                      help='sample three GLES 3.2 mip levels scaled from half-float framebuffers')
    mode.add_argument('--public-gles32-region-copy-draw', dest='public_gles_textures',
                      action='store_const', const='3.2 region-copy draw',
                      help='replay projected lookups after GLES 3.2 array and mip image copies')
    mode.add_argument('--public-gles32-multisample-copy-draw', dest='public_gles_textures',
                      action='store_const', const='3.2 multisample-copy draw',
                      help='replay a GLES 3.2 copy and fetch four stored samples')
    mode.add_argument('--public-gles31-projective-offset-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 projective-offset draw',
                      help='check signed texel offsets and an integer fetch driven by textureSize')
    mode.add_argument('--public-gles31-mip-sampler-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 mip-sampler draw',
                      help='check trilinear filtering with a bound sampler, LOD limits and a swizzled mip update')
    mode.add_argument('--public-gles31-generated-mips-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 generated-mips draw',
                      help='check generated mip texels after updating the immutable base image')
    for group in GLES_UPLOAD_FORMATS:
        mode.add_argument(f'--public-gles31-uploads-{group}', dest='public_gles_textures',
                          action='store_const', const=f'3.1 {group} uploads',
                          help=f'check protected uploads and sampling of {group} textures')
    mode.add_argument('--public-gles32-helper-derivatives-draw', dest='public_gles_textures',
                      action='store_const', const='3.2 helper-derivatives draw',
                      help='replay a GLES 3.2 draw with helper lanes, quad differences and discard')
    mode.add_argument('--public-gles32-fused-rounding-draw', dest='public_gles_textures',
                      action='store_const', const='3.2 fused-rounding draw',
                      help='replay a GLES 3.2 draw with precise fused and separate operations')
    mode.add_argument('--public-gles32-stage-precision-draw', dest='public_gles_textures',
                      action='store_const', const='3.2 stage-precision draw',
                      help='replay precise consumers of VS and FS products across a linked block')
    mode.add_argument('--public-gles31-pointcoord-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 pointcoord draw',
                      help='replay a public GLES 3.1 pointcoord draw')
    mode.add_argument('--public-gles31-index-offset-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 index-offset draw',
                      help='replay a public GLES 3.1 index-offset draw')
    mode.add_argument('--public-gles31-uint-index-offset-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 uint-index-offset draw',
                      help='replay a public GLES 3.1 uint index-offset and base-vertex draw')
    mode.add_argument('--public-gles31-indexed-strip-offset-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 indexed-strip-offset draw',
                      help='replay a public GLES 3.1 indexed triangle-strip offset and base-vertex draw')
    mode.add_argument('--public-gles31-lowp-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 lowp draw',
                      help='replay a public GLES 3.1 lowp draw')
    mode.add_argument('--public-gles31-frontfacing-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 frontfacing draw',
                      help='replay a public GLES 3.1 frontfacing draw')
    mode.add_argument('--public-gles31-s32-pure-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 s32-pure draw',
                      help='replay a public GLES 3.1 s32-pure draw')
    mode.add_argument('--public-gles31-u32-pure-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 u32-pure draw',
                      help='replay a public GLES 3.1 u32-pure draw')
    mode.add_argument('--public-gles31-u16-pure-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 u16-pure draw',
                      help='replay a public GLES 3.1 u16-pure draw')
    mode.add_argument('--public-gles31-s16-pure-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 s16-pure draw',
                      help='replay a public GLES 3.1 s16-pure draw')
    mode.add_argument('--public-gles31-u8-pure-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 u8-pure draw',
                      help='replay a public GLES 3.1 u8-pure draw')
    mode.add_argument('--public-gles31-s8-pure-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 s8-pure draw',
                      help='replay a public GLES 3.1 s8-pure draw')
    mode.add_argument('--public-gles31-depth-greater-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 depth-greater draw',
                      help='replay a public GLES 3.1 depth-greater draw')
    mode.add_argument('--public-gles31-invalid-depth-state-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 invalid-depth-state draw',
                      help='replay a public GLES 3.1 invalid depth state rejection draw')
    mode.add_argument('--public-gles31-depth-always-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 depth-always draw',
                      help='replay a public GLES 3.1 depth-always draw')
    mode.add_argument('--public-gles31-depth-never-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 depth-never draw',
                      help='replay a public GLES 3.1 depth-never draw')
    mode.add_argument('--public-gles31-depth-notequal-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 depth-notequal draw',
                      help='replay a public GLES 3.1 depth-notequal draw')
    mode.add_argument('--public-gles31-depth-gequal-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 depth-gequal draw',
                      help='replay a public GLES 3.1 depth-gequal draw')
    mode.add_argument('--public-gles31-depth-lequal-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 depth-lequal draw',
                      help='replay a public GLES 3.1 depth-lequal draw')
    mode.add_argument('--public-gles31-depth-equal-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 depth-equal draw',
                      help='replay a public GLES 3.1 depth-equal draw')
    mode.add_argument('--public-gles31-depth-write-mask-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 depth-write-mask draw',
                      help='replay a public GLES 3.1 masked depth-write draw')
    mode.add_argument('--public-gles31-d24-translated-planes-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 d24-translated-planes draw',
                      help='replay a pair of translated D24 triangles straddling the half-depth tie')
    mode.add_argument('--public-gles31-d24-depth-quantization-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 d24-depth-quantization draw',
                      help='replay a public GLES 3.1 D24 depth-quantization draw')
    mode.add_argument('--public-gles31-color-mask-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 color-mask draw',
                      help='replay a public GLES 3.1 masked color-write draw')
    mode.add_argument('--public-gles31-color-mask-zero-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 color-mask-zero draw',
                      help='replay a public GLES 3.1 zero color-write mask draw')
    mode.add_argument('--public-gles31-blend-minmax-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-minmax draw',
                      help='replay a public GLES 3.1 separate MIN/MAX blend draw')
    mode.add_argument('--public-gles31-blend-dst-color-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-dst-color draw',
                      help='replay a public GLES 3.1 destination-colour blend draw')
    mode.add_argument('--public-gles31-blend-src-color-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-src-color draw',
                      help='replay a public GLES 3.1 source-colour blend draw')
    mode.add_argument('--public-gles31-blend-inv-src-color-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-inv-src-color draw',
                      help='replay a public GLES 3.1 inverse source-colour blend draw')
    mode.add_argument('--public-gles31-blend-dst-alpha-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-dst-alpha draw',
                      help='replay a public GLES 3.1 destination-alpha blend draw')
    mode.add_argument('--public-gles31-blend-inv-dst-alpha-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-inv-dst-alpha draw',
                      help='replay a public GLES 3.1 inverse destination-alpha blend draw')
    mode.add_argument('--public-gles31-blend-src-alpha-fract-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-src-alpha-fract draw',
                      help='replay a public GLES 3.1 fractional source-alpha blend draw')
    mode.add_argument('--public-gles31-blend-alpha-subtract-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-alpha-subtract draw',
                      help='replay a public GLES 3.1 separate ADD/SUBTRACT blend draw')
    mode.add_argument('--public-gles31-blend-reverse-alpha-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-reverse-alpha draw',
                      help='replay a public GLES 3.1 separate ADD/REVERSE_SUBTRACT blend draw')
    mode.add_argument('--public-gles31-blend-inv-dst-color-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-inv-dst-color draw',
                      help='replay a public GLES 3.1 inverse destination-colour blend draw')
    mode.add_argument('--public-gles31-blend-cull-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-cull draw',
                      help='replay a public GLES 3.1 additive blend and back-face cull draw')
    mode.add_argument('--public-gles31-blend-src-alpha-saturate-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-src-alpha-saturate draw',
                      help='replay a public GLES 3.1 source-alpha-saturate blend draw')
    mode.add_argument('--public-gles31-invalid-vertex-binding-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 invalid-vertex-binding draw',
                      help='replay a public GLES 3.1 invalid vertex binding rejection draw')
    mode.add_argument('--public-gles31-invalid-attribute-binding-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 invalid-attribute-binding draw',
                      help='replay a public GLES 3.1 invalid attribute binding rejection draw')
    mode.add_argument('--public-gles31-invalid-attribute-state-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 invalid-attribute-state draw',
                      help='replay a public GLES 3.1 invalid attribute state rejection draw')
    mode.add_argument('--public-gles31-additive-blend-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 additive-blend draw',
                      help='replay a public GLES 3.1 additive blend draw')
    mode.add_argument('--public-gles31-blend-separate-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-separate draw',
                      help='replay a public GLES 3.1 separate blend draw')
    mode.add_argument('--public-gles31-blend-constant-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-constant draw',
                      help='replay a public GLES 3.1 constant blend draw')
    mode.add_argument('--public-gles31-blend-color-clamp-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-color-clamp draw',
                      help='replay a public GLES 3.1 clamped blend-color draw')
    mode.add_argument('--public-gles31-blend-constant-alpha-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-constant-alpha draw',
                      help='replay a public GLES 3.1 constant-alpha blend draw')
    mode.add_argument('--public-gles31-blend-inv-constant-color-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-inv-constant-color draw',
                      help='replay a public GLES 3.1 inverse constant-colour blend draw')
    mode.add_argument('--public-gles31-blend-inv-constant-alpha-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-inv-constant-alpha draw',
                      help='replay a public GLES 3.1 inverse constant-alpha blend draw')
    mode.add_argument('--public-gles31-blend-mask-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-mask draw',
                      help='replay a public GLES 3.1 blend with color mask draw')
    mode.add_argument('--public-gles31-blend-subtract-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-subtract draw',
                      help='replay a public GLES 3.1 subtract blend draw')
    mode.add_argument('--public-gles31-blend-depth-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-depth draw',
                      help='replay a public GLES 3.1 blend and depth draw')
    mode.add_argument('--public-gles31-blend-depth-scissor-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-depth-scissor draw',
                      help='replay a public GLES 3.1 blend, depth and scissor draw')
    mode.add_argument('--public-gles31-stencil-test-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 stencil-test draw',
                      help='replay a public GLES 3.1 stencil test draw')
    mode.add_argument('--public-gles31-stencil-always-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 stencil-always draw',
                      help='replay a public GLES 3.1 stencil always-test draw')
    mode.add_argument('--public-gles31-stencil-scissor-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 stencil-scissor draw',
                      help='replay a public GLES 3.1 stencil and scissor combo draw')
    mode.add_argument('--public-gles31-stencil-lequal-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 stencil-lequal draw',
                      help='replay a public GLES 3.1 stencil LEQUAL test draw')
    mode.add_argument('--public-gles31-stencil-gequal-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 stencil-gequal draw',
                      help='replay a public GLES 3.1 stencil GEQUAL test draw')
    mode.add_argument('--public-gles31-stencil-greater-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 stencil-greater draw',
                      help='replay a public GLES 3.1 stencil GREATER test draw')
    mode.add_argument('--public-gles31-stencil-less-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 stencil-less draw',
                      help='replay a public GLES 3.1 stencil LESS test draw')
    mode.add_argument('--public-gles31-stencil-notequal-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 stencil-notequal draw',
                      help='replay a public GLES 3.1 stencil NOTEQUAL test draw')
    mode.add_argument('--public-gles31-invalid-stencil-state-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 invalid-stencil-state draw',
                      help='replay a public GLES 3.1 invalid stencil state rejection draw')
    mode.add_argument('--public-gles31-stencil-two-sided-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 stencil-two-sided draw',
                      help='replay a public GLES 3.1 two-sided stencil draw')
    mode.add_argument('--public-gles31-stencil-ops-wrap-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 stencil-ops-wrap draw',
                      help='replay a public GLES 3.1 stencil wrap-op draw')
    mode.add_argument('--public-gles31-blend-stencil-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-stencil draw',
                      help='replay a public GLES 3.1 additive blend and stencil draw')
    mode.add_argument('--public-gles31-depth-stencil-combo-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 depth-stencil-combo draw',
                      help='replay a public GLES 3.1 depth and stencil test combo draw')
    mode.add_argument('--public-gles31-blend-depth-stencil-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-depth-stencil draw',
                      help='replay a public GLES 3.1 additive blend, depth and stencil combo draw')
    mode.add_argument('--public-gles31-depth-stencil-scissor-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 depth-stencil-scissor draw',
                      help='replay a public GLES 3.1 depth, stencil and scissor combo draw')
    mode.add_argument('--public-gles31-blend-alpha-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-alpha draw',
                      help='replay a public GLES 3.1 source-alpha blend draw')
    mode.add_argument('--public-gles31-blend-reverse-subtract-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 blend-reverse-subtract draw',
                      help='replay a public GLES 3.1 reverse subtract blend draw')
    mode.add_argument('--public-gles31-invalid-blend-state-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 invalid-blend-state draw',
                      help='replay a public GLES 3.1 invalid blend state rejection draw')
    mode.add_argument('--public-gles31-four-attachments-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 four-attachments draw',
                      help='replay a public GLES 3.1 four-color-attachment draw')
    mode.add_argument('--public-gles31-four-attachments-scissor-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 four-attachments-scissor draw',
                      help='replay a public GLES 3.1 scissored four-color-attachment draw')
    mode.add_argument('--public-gles31-four-attachments-blend-depth-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 four-attachments-blend-depth draw',
                      help='replay a public GLES 3.1 four-attachment blend and depth draw')
    mode.add_argument('--public-gles31-four-attachments-blend-depth-stencil-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 four-attachments-blend-depth-stencil draw',
                      help='replay a public GLES 3.1 four-attachment blend, depth and stencil draw')
    mode.add_argument('--public-gles31-four-attachments-blend-depth-scissor-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 four-attachments-blend-depth-scissor draw',
                      help='replay a public GLES 3.1 four-attachment blend, depth and scissor draw')
    mode.add_argument('--public-gles31-four-attachments-independent-blend-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 four-attachments-independent-blend draw',
                      help='replay a public GLES 3.1 four-attachment independent indexed blend draw')
    mode.add_argument('--public-gles31-four-attachments-independent-blend-depth-stencil-draw',
                      dest='public_gles_textures',
                      action='store_const', const='3.1 four-attachments-independent-blend-depth-stencil draw',
                      help='replay a public GLES 3.1 four-attachment independent indexed blend, depth and stencil draw')
    mode.add_argument('--public-gles31-shared-edge-clip-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 shared-edge-clip draw',
                      help='replay two clipped triangles sharing an edge at large W')
    mode.add_argument('--public-gles31-shared-edge-clip-cw-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 shared-edge-clip-cw draw',
                      help='replay clockwise clipped triangles sharing an edge at small W')
    mode.add_argument('--public-gles31-clip-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 clip draw',
                      help='replay a public GLES 3.1 near/far clip draw')
    mode.add_argument('--public-gles31-viewport-scissor-clip-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 viewport-scissor-clip draw',
                      help='replay a public GLES 3.1 combined viewport/scissor/clip draw')
    mode.add_argument('--public-gles31-invalid-viewport-scissor-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 invalid-viewport-scissor draw',
                      help='replay a public GLES 3.1 invalid viewport/scissor rejection draw')
    mode.add_argument('--public-gles31-clip-state-combo-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 clip-state-combo draw',
                      help='replay a public GLES 3.1 clip/viewport/scissor/depth/cull/offset combo draw')
    mode.add_argument('--public-gles31-line-guard-band-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 line-guard-band draw',
                      help='replay a public GLES 3.1 line draw with extreme finite coordinates')
    mode.add_argument('--public-gles31-line-clip-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 line-clip draw',
                      help='replay a public GLES 3.1 near/far line-clip draw')
    mode.add_argument('--public-gles31-clip-boundary-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 clip-boundary draw',
                      help='replay a public GLES 3.1 near/far clip-boundary draw')
    mode.add_argument('--public-gles31-line-clip-varying-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 line-clip-varying draw',
                      help='replay a public GLES 3.1 near/far line-clip varying draw')
    mode.add_argument('--public-gles31-invalid-clip-state-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 invalid-clip-state draw',
                      help='replay a public GLES 3.1 invalid clip-state rejection draw')
    mode.add_argument('--public-gles31-side-clip-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 side-clip draw',
                      help='replay a public GLES 3.1 side-plane clip draw')
    mode.add_argument('--public-gles31-point-guard-band-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 point-guard-band draw',
                      help='replay a public GLES 3.1 point draw with extreme finite coordinates')
    mode.add_argument('--public-gles31-point-clip-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 point-clip draw',
                      help='replay a public GLES 3.1 near/far point-clip draw')
    mode.add_argument('--public-gles31-perspective-clip-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 perspective-clip draw',
                      help='replay a public GLES 3.1 homogeneous-w clip draw')
    mode.add_argument('--public-gles31-perspective-extreme-varying-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 perspective-extreme-varying draw',
                      help='replay a public GLES 3.1 extreme homogeneous-w varying clip draw')
    mode.add_argument('--public-gles31-perspective-extreme-clip-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 perspective-extreme-clip draw',
                      help='replay a public GLES 3.1 extreme homogeneous-w clip draw')
    mode.add_argument('--public-gles31-clip-varying-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 clip-varying draw',
                      help='replay a public GLES 3.1 near/far clip varying draw')
    mode.add_argument('--public-gles31-scissor-clear-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 scissor-clear draw',
                      help='replay a public GLES 3.1 scissored color clear draw')
    mode.add_argument('--public-gles31-scissor-clear-empty-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 scissor-clear-empty draw',
                      help='replay a public GLES 3.1 empty-scissor color clear draw')
    mode.add_argument('--public-gles31-scissor-outside-clear-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 scissor-outside-clear draw',
                      help='replay a public GLES 3.1 outside-scissor color clear draw')
    mode.add_argument('--public-gles31-cull-front-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 cull-front draw',
                      help='replay a public GLES 3.1 front-face cull draw')
    mode.add_argument('--public-gles31-cull-front-cw-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 cull-front-cw draw',
                      help='replay a public GLES 3.1 CW front face-cull draw')
    mode.add_argument('--public-gles31-invalid-cull-state-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 invalid-cull-state draw',
                      help='replay a public GLES 3.1 invalid cull state rejection draw')
    mode.add_argument('--public-gles31-cull-back-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 cull-back draw',
                      help='replay a public GLES 3.1 default back-face cull draw')
    mode.add_argument('--public-gles31-cull-front-back-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 cull-front-back draw',
                      help='replay a public GLES 3.1 front-and-back face cull draw')
    mode.add_argument('--public-gles31-flat-varying-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 flat-varying draw',
                      help='replay a public GLES 3.1 flat-varying draw')
    mode.add_argument('--public-gles31-flat-multi-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 flat-multi draw',
                      help='replay a public GLES 3.1 multi-primitive flat-varying draw')
    mode.add_argument('--public-gles31-flat-clip-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 flat-clip draw',
                      help='replay a public GLES 3.1 near/far clipped flat-varying draw')
    mode.add_argument('--public-gles31-triangle-fan-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 triangle-fan draw',
                      help='replay a public GLES 3.1 triangle-fan draw')
    mode.add_argument('--public-gles31-offset-attribute-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 offset-attribute draw',
                      help='replay a public GLES 3.1 offset-attribute draw')
    mode.add_argument('--public-gles31-triangle-strip-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 triangle-strip draw',
                      help='replay a public GLES 3.1 triangle-strip draw')
    mode.add_argument('--public-gles31-line-loop-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 line-loop draw',
                      help='replay a public GLES 3.1 line-loop draw')
    mode.add_argument('--public-gles31-line-strip-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 line-strip draw',
                      help='replay a public GLES 3.1 line-strip draw')
    mode.add_argument('--public-gles31-first-vertex-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 first-vertex draw',
                      help='replay a public GLES 3.1 first-vertex draw')
    mode.add_argument('--public-gles31-facing-cull-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 facing-cull draw',
                      help='replay a public GLES 3.1 facing-cull draw')
    mode.add_argument('--public-gles31-point-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 point draw',
                      help='replay a public GLES 3.1 point draw')
    mode.add_argument('--public-gles31-point-subpixel-boundary-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 point-subpixel-boundary draw',
                      help='replay a public GLES 3.1 point subpixel-boundary draw')
    mode.add_argument('--public-gles31-point-size-clamp-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 point-size-clamp draw',
                      help='replay a public GLES 3.1 non-positive point-size clamp draw')
    mode.add_argument('--public-gles31-nan-point-size-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 nan-point-size draw',
                      help='replay a public GLES 3.1 NaN point-size clamp draw')
    mode.add_argument('--public-gles31-zero-point-size-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 zero-point-size draw',
                      help='replay a public GLES 3.1 zero point-size clamp draw')
    mode.add_argument('--public-gles31-point-sizes-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 point-sizes draw',
                      help='replay a public GLES 3.1 per-vertex point-size draw')
    mode.add_argument('--public-gles31-point-max-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 point-max draw',
                      help='replay a public GLES 3.1 maximum-point-size draw')
    mode.add_argument('--public-gles31-geometry-draw', dest='public_gles_textures',
                      action='store_const', const='3.1 geometry draw',
                      help='replay a public GLES 3.1 geometry draw through the joint route')
    mode.add_argument('--public-gles32-reset-draw', dest='public_gles_textures',
                      action='store_const', const='3.2 reset draw',
                      help='cancel a live GLES 3.2 geometry draw and check reset delivery')
    mode.add_argument('--public-gles32-timeout-draw', dest='public_gles_textures',
                      action='store_const', const='3.2 timeout draw',
                      help='abort a live GLES 3.2 geometry draw with a modeled timeout and check both contexts')
    for stage in PATCH_FETCHES:
        mode.add_argument(f'--public-gles32-{stage}-fetch-fault-draw', dest='public_gles_textures',
                          action='store_const', const=f'3.2 {stage} fetch fault draw',
                          help=f'fault the {stage.upper()} entry instruction and retry without reset')
    for stage in SELECTOR_STAGES:
        mode.add_argument(f'--public-gles32-{stage}-selector-fault-draw', dest='public_gles_textures',
                          action='store_const', const=f'3.2 {stage} selector fault draw',
                          help=f'fault the {stage.upper()} default uniform selector and retry without reset')
    mode.add_argument('--public-gles32-ubo-fault-draw', dest='public_gles_textures',
                      action='store_const', const='3.2 UBO fault draw',
                      help='retry a robust GLES 3.2 patch after an in-range joint UBO read error')
    mode.add_argument('--public-gles32-fragment-fetch-fault-draw', dest='public_gles_textures',
                      action='store_const', const='3.2 fragment fetch fault draw',
                      help='retry a robust patch after a physical fragment instruction fetch error')
    mode.add_argument('--public-gles32-fragment-ubo-fault-draw', dest='public_gles_textures',
                      action='store_const', const='3.2 fragment UBO fault draw',
                      help='retry a robust patch after a physical fragment UBO read error')
    mode.add_argument('--public-gles32-vertex-fault-draw', dest='public_gles_textures',
                      action='store_const', const='3.2 vertex fault draw',
                      help='retry a robust GLES 3.2 geometry draw after a physical vertex read error')
    mode.add_argument('--public-gles32-scheduler-timeout-draw', dest='public_gles_textures',
                      action='store_const', const='3.2 scheduler timeout draw',
                      help='time out a robust GLES 3.2 scheduler job and check independent reset causes')
    mode.add_argument('--public-gles32-joint-capacity-draw', dest='public_gles_textures',
                      action='store_const', const='3.2 joint capacity draw',
                      help='verify five public graphics stages with 60 distinct full-size blocks and 80 textures')
    mode.add_argument('--public-gles32-joint-shared-draw', dest='public_gles_textures',
                      action='store_const', const='3.2 joint shared draw',
                      help='verify a full-size block shared by all five stages alongside 55 others and 80 textures')
    mode.add_argument('--public-gles32-bounding-box-draw', dest='public_gles_textures',
                      action='store_const', const='3.2 bounding box draw',
                      help='check identical patch results with default and reduced primitive bounding boxes')
    mode.add_argument('--public-gles32-joint-uniforms', dest='public_gles_textures',
                      action='store_const', const='3.2 joint uniforms',
                      help='verify runtime TCS, TES and GS uniform selection across two draws')
    mode.add_argument('--public-gles32-joint-uniform-range', dest='public_gles_textures',
                      action='store_const', const='3.2 joint uniform range',
                      help='verify the same indexed loads with a short and then full UBO range')
    mode.add_argument('--public-gles32-geometry-draw', dest='public_gles_textures',
                      action='store_const', const='3.2 geometry draw',
                      help='replay a public GLES 3.2 geometry draw through the joint route')
    mode.add_argument('--public-gles31-bounded-textures', dest='public_gles_textures', action='store_const',
                      const='3.1 bounded textures', help='replay robust vertex and fragment buffer texture fetches')
    mode.add_argument('--public-gles31-combined-textures', dest='public_gles_textures', action='store_const',
                      const='3.1 combined textures', help='replay public GLES buffer sampling, multisample arrays and gather together')
    mode.add_argument('--public-gl-texture-gather', dest='public_gles_textures', action='store_const',
                      const='texture gather', help='replay the default OpenGL texture gather extension')
    mode.add_argument('--public-gles-astc', dest='public_gles_textures', action='store_const', const='native ASTC',
                      help='replay an original compressed OpenGL ES texture upload and draw')
    mode.add_argument('--public-gles-astc-blocks', dest='public_gles_textures', action='store_const',
                      const='native ASTC block modes', help='replay general LDR and rejected ASTC blocks')
    mode.add_argument('--public-gles-astc-blocks-srgb', dest='public_gles_textures', action='store_const',
                      const='native ASTC sRGB block modes',
                      help='replay general sRGB LDR and rejected ASTC blocks')
    mode.add_argument('--public-gles-astc-subimage', dest='public_gles_textures', action='store_const',
                      const='native ASTC subimage', help='replay a public OpenGL ES compressed block replacement')
    mode.add_argument('--public-gles-astc-linear', dest='public_gles_textures', action='store_const',
                      const='native ASTC linear', help='replay all linear OpenGL ES ASTC LDR footprints')
    mode.add_argument('--public-gles-astc-srgb', dest='public_gles_textures', action='store_const',
                      const='native ASTC sRGB', help='replay all sRGB OpenGL ES ASTC LDR footprints')
    mode.add_argument('--public-gles-etc2', dest='public_gles_textures', action='store_const',
                      const='native ETC2/EAC', help='replay all ten core OpenGL ES ETC2 and EAC formats')
    mode.add_argument('--public-gles-texture-capacity', dest='public_gles_textures', action='store_const',
                      const='sixteen vertex and fragment textures',
                      help='replay a public OpenGL ES draw using all sixteen vertex and fragment texture units')
    mode.add_argument('--gallium-sampler-array', choices=('first', 'last'),
                      help='replay an original ordinary fragment draw using a sampler array endpoint')
    mode.add_argument('--gallium-nested-sampler-array', type=int, choices=(6, 9),
                      help='replay a dynamic two-dimensional sampler array at the named flattened slot')
    mode.add_argument('--gallium-special-textures', action='store_true',
                      help='replay an ordinary draw with buffer, cube-array, multisample-array and stencil textures')
    mode.add_argument('--gallium-packed-stencil', action='store_true',
                      help='replay depth and stencil texture views of the same original packed attachments')
    mode.add_argument('--gallium-rendered-msaa', action='store_true',
                      help='render to a multisample array layer and sample the original attachment')
    mode.add_argument('--gallium-rendered-cube-array', action='store_true',
                      help='render to a cube-array face and sample the original attachment')
    mode.add_argument('--gallium-indirect-draw', choices=('arrays', 'elements'),
                      help='replay an instanced draw sourced from a Gallium indirect parameter buffer')
    mode.add_argument('--public-gl-indirect-draw', choices=('arrays', 'elements'),
                      help='replay an original public OpenGL indirect draw')
    parser.add_argument('--depth-texture-target', choices=('1d', '2d'),
                        help='check OpenGL comparison controls on this depth texture target')
    parser.add_argument('--depth-texture-bits', type=int, choices=(16, 24),
                        help='check this depth texture format in the protected draw')
    parser.add_argument('--depth-texture-clamp', action='store_true',
                        help='check GL_CLAMP and original-coordinate mip selection')
    parser.add_argument('--default-shadow-capability', action='store_true',
                        help='require shadow comparison through default Mesa capability negotiation')
    parser.add_argument('--gles-depth-texture', action='store_true',
                        help='require a 2D shadow comparison through default GLES 3.1')
    parser.add_argument('--shadow-compare', choices=('lequal', 'gequal', 'none'),
                        help='use an OpenGL comparison function or sample linearly with comparison disabled')
    parser.add_argument('--samples', type=int, choices=(1,2,4))
    parser.add_argument('--timeout', type=int, default=3600)
    parser.add_argument('--attachmentless-layers', type=int, default=1, choices=range(1, 257),
                        metavar='1..256', help='layer count expected from the original attachmentless draw')
    parser.add_argument('--hold-patch-fetch', choices=(*PATCH_FETCHES, 'fs'))
    args = parser.parse_args(argv)
    if args.hold_patch_fetch and args.public_gles_textures not in (
            '3.2 reset draw', '3.2 timeout draw', '3.2 scheduler timeout draw'):
        parser.error('--hold-patch-fetch requires a public GLES 3.2 reset draw')
    if args.attachmentless_layers != 1 and not args.public_gl_attachmentless:
        parser.error('--attachmentless-layers requires --public-gl-attachmentless')
    if (args.depth_texture_target or args.depth_texture_bits or args.shadow_compare or args.default_shadow_capability or
            args.depth_texture_clamp) and not args.public_gl_depth_texture:
        parser.error('depth-texture options require --public-gl-depth-texture')
    shared_profile = SAMPLE_JOINT_GEOMETRY_PROFILE if args.joint_verilator_rtl else None
    if args.gallium_screen_linear and not shared_profile:
        parser.error('screen-linear interpolation requires shared Verilator discovery')
    if args.shadow_compare == 'none' and (not shared_profile or args.depth_texture_clamp):
        parser.error('ordinary depth filtering requires shared Verilator discovery and edge clamping')
    if args.default_shadow_capability and (not shared_profile or args.shadow_compare not in ('lequal', 'gequal')):
        parser.error('default shadow capability requires shared Verilator discovery and an OpenGL comparison function')
    if args.gles_depth_texture and (not args.default_shadow_capability or args.depth_texture_target != '2d'
                                    or args.depth_texture_clamp):
        parser.error('GLES requires default shadow capability, a 2D target and edge clamping')
    minimum = args.public_gles_sample_minimum
    gles_sample_rate = minimum is not None or args.public_gl_sample_rate in ('gles', 'gles-interpolation')
    if gles_sample_rate and not shared_profile:
        parser.error('GLES sample-rate replay requires shared Verilator discovery')
    draw = args.gallium_draw or args.gallium_draw_mask or args.gallium_draw_pixel_mask or args.gallium_draw_discard
    robust_buffers = args.public_gles32_robust_fragment_buffers
    volume = args.public_gles32_robust_image_depth
    cube = args.public_gles32_robust_image_cube
    layered = args.public_gles32_robust_image_layers or volume or cube
    signed_atomic = args.public_gles32_robust_image_signed_atomics
    float_exchange = args.public_gles32_robust_image_float_exchange
    atomic = signed_atomic or float_exchange or args.public_gles32_robust_image_atomics
    robust_images = args.public_gles32_robust_fragment_images or args.public_gles32_robust_combined_stores or layered or atomic
    stores = args.public_gles31_combined_stores or args.public_gles32_robust_combined_stores
    combined = args.public_gles31_combined_outputs or stores
    images = args.public_gles31_fragment_images or robust_images or combined
    if robust_buffers or args.public_gles31_fragment_buffers or images:
        from native_fragment_buffer_oracle import fragment_profile, verify_fragment_draw
        if not shared_profile or args.program or args.samples not in (None, 1):
            parser.error('fragment resources require the shared model, producer programs and a single sample')
        robust = robust_buffers or robust_images
        generation = strict_json(regular(args.executor_qualification.absolute().parent / 'generation.json'))
        profile = fragment_profile(generation.get('resource_bounds', False), robust)
        verify_case = partial(verify_fragment_draw, images=images, robust=robust, owner_profile=profile,
                              atomic=atomic, atomic_format=29 if float_exchange else 13 if signed_atomic else 14,
                              combined=combined, stores=stores,
                              target=3 if volume else 2 if cube else int(layered))
        run(args, owner_profile=profile, input_name='gl-vertex-inputs.json',
            source_paths=('{ipc}/original-vs.words', '{ipc}/original-fs.words'),
            verify_case=verify_case, fragment_images=images, robust_fragment=robust,
            context=GALLIUM_SAMPLE_IDENTITY, gl_color_readback=True)
        print('Robust GLES 3.2 four short SSBOs, atomic returns, images and MRT: PASS' if stores and robust else
              'Default GLES 3.1 four contended SSBOs, indexed stores, images and MRT: PASS' if stores else
              'Default GLES 3.1 four images, four storage blocks and four colors: PASS' if combined else
              'Public GLES 3.2 robust SSBO stores, guard, counter and cleanup: PASS' if robust_buffers else
              'Public GLES 3.2 robust R32F exchange bits, contention and cleanup: PASS' if float_exchange else
              'Public GLES 3.2 robust R32I atomic bounds, old values and cleanup: PASS' if signed_atomic else
              'Public GLES 3.2 robust image atomic bounds, old values and cleanup: PASS' if atomic else
              'Public GLES 3.2 robust cube face bounds, dimensions and cleanup: PASS' if cube else
              'Public GLES 3.2 robust 3D mip depth, slice bounds and cleanup: PASS' if volume else
              'Public GLES 3.2 robust array layer bounds, dimensions and cleanup: PASS' if layered else
              'Public GLES 3.2 robust fragment image edges, neighboring mips and cleanup: PASS' if robust_images else
              'Public GLES 3.1 fragment images matched original views, stores, pixels and cleanup: PASS' if images else
              'Public GLES 3.1 fragment buffers matched original views, pixels, SSBO stores, counter and cleanup: PASS')
        return
    if args.public_gles_typed_mrt is not None or args.gallium_typed_rgb:
        if not shared_profile or args.program or args.samples not in (None, 1):
            parser.error('typed MRT requires the shared Verilator model, producer programs and a single sample')
        group = 'rgb' if args.gallium_typed_rgb else args.public_gles_typed_mrt
        run(args, owner_profile=shared_profile, input_name='gl-vertex-inputs.json',
            source_paths=('{ipc}/original-vs.words', '{ipc}/original-fs.words'),
            verify_case=partial(verify_typed_mrt, owner_profile=shared_profile, group=group),
            context=GALLIUM_SAMPLE_IDENTITY, gl_color_readback=True, typed_mrt=group)
        label = 'Gallium typed RGB' if group == 'rgb' else f'Public GLES typed MRT {group}'
        print(f'{label} matched four original attachments, guards, GNY2 and cleanup: PASS')
        return
    if shared_profile and not (args.public_gl_attachmentless or args.public_gl_depth_texture or args.public_gl_multisample or
                               args.public_gl_sample_rate or minimum or args.public_gl_indexed_blend or
                               args.public_gles_advanced_blend or args.public_gles_textures or
                               args.gallium_sample_qualifiers or args.gallium_screen_linear or args.gallium_sampler_array or
                               args.gallium_nested_sampler_array or
                               args.gallium_special_textures or args.gallium_packed_stencil or
                               args.gallium_rendered_msaa or args.gallium_rendered_cube_array or
                               args.gallium_extended_multiply or args.gallium_half_packing or
                               args.gallium_normalized_packing or args.gallium_integer_bitfields or args.gallium_integer_arithmetic or
                               args.gallium_indirect_draw or args.public_gl_indirect_draw or
                               args.gallium_resolve or draw):
        parser.error('the shared Verilator executor requires an original GL or Gallium sample replay')

    if args.public_gl_attachmentless:
        if not shared_profile or args.program:
            parser.error('public attachmentless replay requires the shared Verilator model and its own draw')
        samples = args.samples or 1
        run(args, owner_profile=shared_profile, input_name='gl-vertex-inputs.json',
            source_paths=('{ipc}/original-vs.words', '{ipc}/original-fs.words'),
            verify_case=partial(verify_public_attachmentless_draw, owner_profile=shared_profile,
                                layers=args.attachmentless_layers, samples=samples),
            context=GALLIUM_SAMPLE_IDENTITY, attachmentless=True)
        print(f'Original Mesa attachmentless draw matched {16 * samples} samples across '
              f'{args.attachmentless_layers} framebuffer layers, GNY2 and observed cleanup: PASS')
        return

    if args.public_gl_indexed_blend:
        if not shared_profile or args.program:
            parser.error('public OpenGL indexed blending requires shared Verilator discovery and its own programs')
        samples = args.samples or 4
        depth_bits = 32 if args.public_gl_indexed_blend == 'd32fs8' else 24
        run(args, owner_profile=shared_profile, input_name='gl-vertex-inputs.json',
            source_paths=('{ipc}/original-vs.words', '{ipc}/original-fs.words'),
            verify_case=partial(verify_public_indexed_blend_draw, owner_profile=shared_profile, samples=samples,
                                depth_bits=depth_bits), context=GALLIUM_SAMPLE_IDENTITY,
            indexed_blend=True, depth_bits=depth_bits)
        print(f'Default OpenGL {samples}x indexed blending with {args.public_gl_indexed_blend.upper()} matched '
              'all four color and depth/stencil images, both GNY2 completions and observed cleanup on one DUT: PASS')
        return

    if args.public_gles_advanced_blend:
        if not shared_profile or args.program or args.samples not in (None, 1):
            parser.error('public GLES advanced blending requires the shared Verilator model and its own 1x draw pair')
        srgb = args.public_gles_advanced_blend == 'srgb'
        run(args, owner_profile=shared_profile, input_name='gl-vertex-inputs.json',
            source_paths=('{ipc}/original-vs.words', '{ipc}/original-fs.words'),
            verify_case=partial(verify_public_advanced_blend_draw, owner_profile=shared_profile, srgb=srgb),
            context=GALLIUM_SAMPLE_IDENTITY, advanced_blend=True)
        format_name = 'sRGB' if srgb else 'RGBA32F'
        print(f'Public OpenGL ES advanced Multiply matched {format_name} pixels, both GNY2 completions, '
              'the API readback and observed cleanup: PASS')
        return

    if args.public_gles_textures:
        if shared_profile and args.public_gles_textures in (
                '3.1 bounded textures', '3.2 cube-array draw', '3.2 sRGB decode draw',
                '3.2 indexed-blend draw', '3.2 Android gather draw'):
            shared_profile = SAMPLE_JOINT_RESOURCE_PROFILE
        dual_stage_msaa = args.public_gles_textures == '3.1 dual-stage-msaa draw'
        samples = 4 if dual_stage_msaa else 1
        if not shared_profile or args.program or args.samples not in (None, samples):
            parser.error(f'public textures require the shared Verilator model and their own {samples}x draw')
        if args.public_gles_textures == '3.1 geometry draw':
            run_public_geometry_live(args)
            print('Public OpenGL ES 3.1 geometry draw matched the joint submission, cleared targets '
                  'and observed cleanup: PASS')
            return
        if args.public_gles_textures == '3.2 reset draw':
            run_public_geometry_live(args, es32=True, fault='admin')
            print('Public GLES 3.2 held read, cancellation drain, one reset notification per context and cleanup: PASS')
            return
        if args.public_gles_textures == '3.2 timeout draw':
            run_public_geometry_live(args, es32=True, fault='watchdog')
            print('Public GLES 3.2 held read, timeout abort, guilty and innocent resets and cleanup: PASS')
            return
        for stage in PATCH_FETCHES:
            if args.public_gles_textures == f'3.2 {stage} fetch fault draw':
                run_public_geometry_live(args, es32=True, fault=f'{stage}-fetch')
                print(f'Robust GLES 3.2 {stage.upper()} fetch fault, no reset and same-context redraw: PASS')
                return
        for stage in SELECTOR_STAGES:
            if args.public_gles_textures == f'3.2 {stage} selector fault draw':
                run_public_geometry_live(args, es32=True, fault=stage)
                print(f'Robust GLES 3.2 {stage.upper()} selector fault, no reset and same-context redraw: PASS')
                return
        if args.public_gles_textures == '3.2 UBO fault draw':
            run_public_geometry_live(args, es32=True, fault='ubo')
            print('Robust GLES 3.2 joint UBO fault, no reset and same-context redraw: PASS')
            return
        if args.public_gles_textures == '3.2 fragment fetch fault draw':
            run_public_geometry_live(args, es32=True, fault='fragment-fetch')
            print('Robust GLES 3.2 fragment fetch fault, no reset and same-context redraw: PASS')
            return
        if args.public_gles_textures == '3.2 fragment UBO fault draw':
            run_public_geometry_live(args, es32=True, fault='fragment-ubo')
            print('Robust GLES 3.2 fragment UBO fault, no reset and same-context redraw: PASS')
            return
        if args.public_gles_textures == '3.2 vertex fault draw':
            run_public_geometry_live(args, es32=True, fault='vertex')
            print('Robust GLES 3.2 vertex fault, no reset and same-context redraw: PASS')
            return
        if args.public_gles_textures == '3.2 scheduler timeout draw':
            run_public_geometry_live(args, es32=True, fault='scheduler')
            print('Robust GLES 3.2 scheduler timeout, idle peer then issuer reset delivery and cleanup: PASS')
            return
        if args.public_gles_textures in ('3.2 joint capacity draw', '3.2 joint shared draw'):
            layout = 'shared' if args.public_gles_textures == '3.2 joint shared draw' else 'distinct'
            run_public_geometry_live(args, es32=True, capacity=layout)
            print(f'GLES 3.2 five-stage {layout} blocks, sampler arrays, multisample targets and cleanup: PASS')
            return
        if args.public_gles_textures == '3.2 bounding box draw':
            run_public_geometry_live(args, es32=True, uniforms='box')
            print('GLES 3.2 primitive bounding box queries, unchanged multisample coverage and cleanup: PASS')
            return
        if args.public_gles_textures in ('3.2 joint uniforms', '3.2 joint uniform range'):
            test = 'range' if args.public_gles_textures == '3.2 joint uniform range' else 'index'
            run_public_geometry_live(args, es32=True, uniforms=test)
            print(f'GLES 3.2 joint UBO {test}, shifted multisample coverage and cleanup: PASS')
            return
        if args.public_gles_textures == '3.2 geometry draw':
            run_public_geometry_live(args, es32=True)
            print('OpenGL ES 3.2 geometry draw matched the joint submission, cleared targets '
                  'and observed cleanup: PASS')
            return
        verify_case, inputs = {
            'border textures': (verify_public_gles_border_draw, 'protected GXS2 state'),
            'standalone stencil texture': (verify_public_gles_stencil_draw, 'the original read-only stencil texture'),
            'standalone stencil clear': (partial(verify_public_gles_stencil_draw, scissored_clear=True),
                                         'the scissored stencil clear and preserved texels'),
            'standalone stencil array': (partial(verify_public_gles_stencil_draw, array=True),
                                         'both original read-only stencil layers'),
            'standalone stencil raster': (verify_public_gles_stencil_raster,
                                          'masked stencil attachment writes and preserved depth and texels'),
            'sixteen vertex and fragment textures': (verify_public_gles_texture_capacity_draw,
                                                     'all sixteen read-only views in both stages'),
            '3.1 dynamic sampler array': (verify_public_gles_sampler_array_draw,
                                          'the original sixteen-entry sampler array and its selector'),
            '3.1 runtime gather offsets': (verify_public_gles_runtime_gather_draw,
                                           'the original two-by-two gather view and its offsets'),
            '3.2 Android gather draw': (verify_public_gles_runtime_gather_draw,
                                        'the original two-by-two gather view and its offsets'),
            '3.2 indexed-blend draw': (verify_public_gles31_four_attachments_independent_blend_draw,
                                       'four indexed blend states and their original attachments'),
            '3.1 multisample texture fetch': (verify_public_gles31_multisample_draw,
                                              'the original read-only multisample texture'),
            '3.1 cube texture fetch': (verify_public_gles31_cube_draw,
                                       'the original read-only cube texture'),
            '3.2 sRGB decode draw': (verify_public_gles_srgb_decode_draw,
                                     'the same texels through sRGB and linear views'),
            '3.2 cube-array draw': (verify_public_gles31_cube_array_draw,
                                    'the original read-only cube array texture'),
            '3.1 cube array texture fetch': (verify_public_gles31_cube_array_draw,
                                             'the original read-only cube array texture'),
            '3.1 scissor draw': (verify_public_gles31_scissor_draw,
                                 'the scissored framebuffer output'),
            '3.1 scissor-clamp draw': (verify_public_gles31_scissor_clamp_draw,
                                       'the scissor-clamp framebuffer output'),
            '3.1 scissor-empty draw': (verify_public_gles31_scissor_empty_draw,
                                       'the scissor-empty framebuffer output'),
            '3.1 scissor-outside draw': (verify_public_gles31_scissor_outside_draw,
                                         'the scissor-outside framebuffer output'),
            '3.1 scissor-negative-origin draw': (verify_public_gles31_scissor_negative_origin_draw,
                                                 'the scissor-negative-origin framebuffer output'),
            '3.1 viewport draw': (verify_public_gles31_viewport_draw,
                                  'the viewport-offset framebuffer output'),
            '3.1 viewport-negative draw': (verify_public_gles31_viewport_negative_draw,
                                          'the viewport-negative framebuffer output'),
            '3.1 viewport-boundary draw': (verify_public_gles31_viewport_boundary_draw,
                                          'the viewport-boundary framebuffer output'),
            '3.1 viewport-min-origin draw': (verify_public_gles31_viewport_min_origin_draw,
                                            'the viewport-min-origin framebuffer output'),
            '3.1 viewport-clamp draw': (verify_public_gles31_viewport_clamp_draw,
                                       'the viewport-clamp framebuffer output'),
            '3.1 line draw': (verify_public_gles31_line_draw,
                              'the horizontal line framebuffer output'),
            '3.1 line-endpoint-precision draw': (verify_public_gles31_line_endpoint_precision_draw,
                                                 'the line-endpoint-precision framebuffer output'),
            '3.1 wide-line draw': (verify_public_gles31_wide_line_draw,
                                   'the wide-line framebuffer output'),
            '3.1 wide-line-max draw': (verify_public_gles31_wide_line_max_draw,
                                       'the wide-line-max framebuffer output'),
            '3.1 invalid-line-width draw': (verify_public_gles31_invalid_line_width_draw,
                                            'the invalid-line-width framebuffer output'),
            '3.1 polygon-offset draw': (verify_public_gles31_polygon_offset_draw,
                                        'the polygon-offset framebuffer output'),
            '3.1 polygon-offset-equal draw': (verify_public_gles31_polygon_offset_equal_draw,
                                              'the polygon-offset-equal framebuffer output'),
            '3.1 polygon-offset-subunit draw': (verify_public_gles31_polygon_offset_subunit_draw,
                                                'the polygon-offset-subunit framebuffer output'),
            '3.1 polygon-offset-factor draw': (verify_public_gles31_polygon_offset_factor_draw,
                                               'the polygon-offset-factor framebuffer output'),
            '3.1 polygon-offset-units draw': (verify_public_gles31_polygon_offset_units_draw,
                                              'the polygon-offset-units framebuffer output'),
            '3.1 polygon-offset-stencil-only-bypass draw': (verify_public_gles31_polygon_offset_stencil_only_bypass_draw,
                                                             'the polygon-offset-stencil-only-bypass framebuffer output'),
            '3.1 d32f-polygon-offset draw': (verify_public_gles31_d32f_polygon_offset_draw,
                                              'the D32F polygon-offset framebuffer and depth output'),
            '3.1 polygon-offset-point-bypass draw': (verify_public_gles31_polygon_offset_point_bypass_draw,
                                                      'the point polygon-offset-bypass framebuffer output'),
            '3.1 polygon-offset-line-bypass draw': (verify_public_gles31_polygon_offset_line_bypass_draw,
                                                     'the line polygon-offset-bypass framebuffer output'),
            '3.1 polygon-offset-no-depth-bypass draw': (verify_public_gles31_polygon_offset_no_depth_bypass_draw,
                                                         'the no-depth polygon-offset-bypass framebuffer output'),
            '3.1 polygon-offset-frag-depth-bypass draw': (verify_public_gles31_polygon_offset_frag_depth_bypass_draw,
                                                           'the shader-depth polygon-offset-bypass framebuffer output'),
            '3.1 polygon-offset-positive draw': (verify_public_gles31_polygon_offset_positive_draw,
                                                 'the polygon-offset-positive framebuffer output'),
            '3.1 polygon-offset-slope draw': (verify_public_gles31_polygon_offset_slope_draw,
                                              'the polygon-offset-slope framebuffer output'),
            '3.1 base-vertex draw': (verify_public_gles31_base_vertex_draw,
                                     'the base-vertex framebuffer output'),
            '3.1 restart draw': (verify_public_gles31_restart_draw,
                                 'the primitive-restart framebuffer output'),
            '3.1 ubyte-restart draw': (verify_public_gles31_ubyte_restart_draw,
                                       'the ubyte-restart framebuffer output'),
            '3.1 ubyte-restart-offset draw': (verify_public_gles31_ubyte_restart_offset_draw,
                                              'the ubyte-restart-offset framebuffer output'),
            '3.1 instanced-restart draw': (verify_public_gles31_instanced_restart_draw,
                                          'the instanced-restart framebuffer output'),
            '3.1 uint-restart draw': (verify_public_gles31_uint_restart_draw,
                                      'the uint-restart framebuffer output'),
            '3.1 uint-restart-offset draw': (verify_public_gles31_uint_restart_offset_draw,
                                             'the uint-restart-offset framebuffer output'),
            '3.1 instanced draw': (verify_public_gles31_instanced_draw,
                                   'the instanced framebuffer output'),
            '3.1 first-vertex-instanced draw': (verify_public_gles31_first_vertex_instanced_draw,
                                                'the first-vertex-instanced framebuffer output'),
            '3.1 indexed-instanced draw': (verify_public_gles31_indexed_instanced_draw,
                                           'the indexed-instanced framebuffer output'),
            '3.1 combined-input draw': (verify_public_gles31_combined_input_draw,
                                        'the combined-input framebuffer output'),
            '3.1 divisor draw': (verify_public_gles31_divisor_draw,
                                 'the divisor framebuffer output'),
            '3.1 depth-range draw': (verify_public_gles31_depth_range_draw,
                                     'the depth-range framebuffer output'),
            '3.1 depth-range-reversed draw': (verify_public_gles31_depth_range_reversed_draw,
                                              'the depth-range-reversed framebuffer output'),
            '3.1 depth-range-clamp draw': (verify_public_gles31_depth_range_clamp_draw,
                                           'the depth-range-clamp framebuffer output'),
            '3.1 vec3-attribute draw': (verify_public_gles31_vec3_attribute_draw,
                                        'the vec3-attribute framebuffer output'),
            '3.1 vec2-attribute draw': (verify_public_gles31_vec2_attribute_draw,
                                        'the vec2-attribute framebuffer output'),
            '3.1 uint-index draw': (verify_public_gles31_uint_index_draw,
                                    'the uint-index framebuffer output'),
            '3.1 ubyte-index draw': (verify_public_gles31_ubyte_index_draw,
                                     'the ubyte-index framebuffer output'),
            '3.1 invalid-index-draw draw': (verify_public_gles31_invalid_index_draw,
                                            'the invalid-index-draw framebuffer output'),
            '3.1 invalid-instanced draw': (verify_public_gles31_invalid_instanced_draw,
                                             'the invalid-instanced framebuffer output'),
            '3.1 normalized-attribute draw': (verify_public_gles31_normalized_attribute_draw,
                                              'the normalized-attribute framebuffer output'),
            '3.1 offset-normalized draw': (verify_public_gles31_offset_normalized_draw,
                                           'the offset-normalized framebuffer output'),
            '3.1 normalized-divisor draw': (verify_public_gles31_normalized_divisor_draw,
                                            'the normalized-divisor framebuffer output'),
            '3.1 mixed-attributes-divisor draw': (verify_public_gles31_mixed_attributes_divisor_draw,
                                                   'the mixed-attributes-divisor framebuffer output'),
            '3.1 offset-normalized-divisor draw': (verify_public_gles31_offset_normalized_divisor_draw,
                                                    'the offset-normalized-divisor framebuffer output'),
            '3.1 divisor-2 draw': (verify_public_gles31_divisor2_draw,
                                   'the divisor-2 framebuffer output'),
            '3.1 s8-normalized draw': (verify_public_gles31_s8_normalized_draw,
                                       'the s8-normalized framebuffer output'),
            '3.1 f16 draw': (verify_public_gles31_f16_draw,
                             'the f16 framebuffer output'),
            '3.1 s8-raw draw': (verify_public_gles31_s8_raw_draw,
                                'the s8-raw framebuffer output'),
            '3.1 u8-raw draw': (verify_public_gles31_u8_raw_draw,
                                'the u8-raw framebuffer output'),
            '3.1 unorm16 draw': (verify_public_gles31_unorm16_draw,
                                 'the unorm16 framebuffer output'),
            '3.1 snorm16 draw': (verify_public_gles31_snorm16_draw,
                                 'the snorm16 framebuffer output'),
            '3.1 s16-raw draw': (verify_public_gles31_s16_raw_draw,
                                 'the s16-raw framebuffer output'),
            '3.1 u16-raw draw': (verify_public_gles31_u16_raw_draw,
                                 'the u16-raw framebuffer output'),
            '3.1 u32-raw draw': (verify_public_gles31_u32_raw_draw,
                                 'the u32-raw framebuffer output'),
            '3.1 s32-raw draw': (verify_public_gles31_s32_raw_draw,
                                 'the s32-raw framebuffer output'),
            '3.1 unorm32 draw': (verify_public_gles31_unorm32_draw,
                                 'the unorm32 framebuffer output'),
            '3.1 snorm32 draw': (verify_public_gles31_snorm32_draw,
                                 'the snorm32 framebuffer output'),
            '3.1 unorm2101010 draw': (verify_public_gles31_unorm2101010_draw,
                                      'the unorm2101010 framebuffer output'),
            '3.1 uint2101010 draw': (verify_public_gles31_uint2101010_draw,
                                     'the uint2101010 framebuffer output'),
            '3.1 fixed16 draw': (verify_public_gles31_fixed16_draw,
                                 'the fixed16 framebuffer output'),
            '3.1 mediump draw': (verify_public_gles31_mediump_draw,
                                 'the mediump framebuffer output'),
            '3.1 uniform-block draw': (verify_public_gles31_uniform_block_draw,
                                       'the uniform-block framebuffer output'),
            '3.1 vertex-uniform-block draw': (verify_public_gles31_vertex_uniform_block_draw,
                                              'the vertex-uniform-block framebuffer output'),
            **{f'3.1 full-input-{name} draw': (partial(verify_public_gles31_full_input_draw, index_width=width),
                                               f'{8 * width}-bit indexed fetch, interpolation and all four images')
               for name, width in INDEX_WIDTHS.items()},
            '3.1 dual-stage-indexed draw': (partial(verify_public_gles31_full_resource_combo_draw,
                                                      dual_stage=True, indexed=True),
                                              'both stages, indexed blending and D24S8 writeback'),
            '3.1 dual-stage-msaa draw': (partial(verify_public_gles31_full_resource_combo_draw,
                                                  dual_stage=True, split=True, indexed=True, samples=4),
                                           'all MRT and D24S8 samples and the attachment-one resolve'),
            '3.1 dual-stage-split draw': (partial(verify_public_gles31_full_resource_combo_draw, dual_stage=True, split=True),
                                               '32 distinct textures and 24 uniform blocks'),
            '3.1 dual-stage-resources draw': (partial(verify_public_gles31_full_resource_combo_draw, dual_stage=True),
                                               'both stages, all 32 samples and 24 uniform blocks'),
            '3.1 full-resource-combo draw': (verify_public_gles31_full_resource_combo_draw,
                                             'the full-resource-combo framebuffer output'),
            '3.1 ubo-alias-limit draw': (verify_public_gles31_ubo_alias_limit_draw,
                                         'the uniform-buffer alias-limit framebuffer output'),
            '3.1 edge-tie draw': (verify_public_gles31_edge_tie_draw,
                                  'the edge-tie framebuffer output'),
            '3.1 fragcoord draw': (verify_public_gles31_fragcoord_draw,
                                   'the fragcoord framebuffer output'),
            '3.1 discard draw': (verify_public_gles31_discard_draw,
                                 'the discard framebuffer output'),
            '3.1 projective draw': (verify_public_gles31_projective_draw,
                                    'projected lookups across three original mip levels'),
            '3.2 region-copy draw': (verify_public_gles31_projective_draw,
                                     'projected lookups across three copied original mip levels'),
            '3.2 typed-blit draw': (verify_public_gles31_projective_draw,
                                    'projected lookups across three scaled original mip levels'),
            '3.2 multisample-copy draw': (partial(verify_public_gles31_multisample_draw, copied=True),
                                          'the copied sample window and surrounding clear pixels'),
            '3.1 projective-offset draw': (partial(verify_public_gles31_projective_draw, offsets=True),
                                           'projected offsets, mip size and offset integer fetch'),
            '3.1 mip-sampler draw': (verify_public_gles31_mip_sampler_draw,
                                     'subimage updates, sampler overrides and trilinear LOD limits'),
            '3.1 generated-mips draw': (partial(verify_public_gles31_mip_sampler_draw, generated=True),
                                        'regenerated immutable mips and trilinear LOD limits'),
            **{f'3.1 {group} uploads': (partial(verify_public_gles31_uploads, group=group),
                                        f'all {group} texture uploads and nearest samples')
               for group in GLES_UPLOAD_FORMATS},
            '3.2 helper-derivatives draw': (partial(verify_public_gles32_fragment_draw, case='helpers'),
                                             'quad gathers, helper derivatives and discard'),
            '3.2 fused-rounding draw': (partial(verify_public_gles32_fragment_draw, case='rounding'),
                                         'signed fused cancellation and precise separate rounding'),
            '3.2 stage-precision draw': (partial(verify_public_gles32_fragment_draw, case='staged'),
                                          'vertex and fragment precision across a linked block'),
            '3.1 pointcoord draw': (verify_public_gles31_pointcoord_draw,
                                    'the pointcoord framebuffer output'),
            '3.1 index-offset draw': (verify_public_gles31_index_offset_draw,
                                      'the index-offset framebuffer output'),
            '3.1 uint-index-offset draw': (verify_public_gles31_uint_index_offset_draw,
                                           'the uint-index-offset framebuffer output'),
            '3.1 indexed-strip-offset draw': (verify_public_gles31_indexed_strip_offset_draw,
                                              'the indexed-strip-offset framebuffer output'),
            '3.1 lowp draw': (verify_public_gles31_lowp_draw,
                              'the lowp framebuffer output'),
            '3.1 frontfacing draw': (verify_public_gles31_frontfacing_draw,
                                     'the frontfacing framebuffer output'),
            '3.1 s32-pure draw': (verify_public_gles31_s32_pure_draw,
                                  'the s32-pure framebuffer output'),
            '3.1 u32-pure draw': (verify_public_gles31_u32_pure_draw,
                                  'the u32-pure framebuffer output'),
            '3.1 u16-pure draw': (verify_public_gles31_u16_pure_draw,
                                  'the u16-pure framebuffer output'),
            '3.1 s16-pure draw': (verify_public_gles31_s16_pure_draw,
                                  'the s16-pure framebuffer output'),
            '3.1 u8-pure draw': (verify_public_gles31_u8_pure_draw,
                                  'the u8-pure framebuffer output'),
            '3.1 s8-pure draw': (verify_public_gles31_s8_pure_draw,
                                  'the s8-pure framebuffer output'),
            '3.1 depth-greater draw': (verify_public_gles31_depth_greater_draw,
                                       'the depth-greater framebuffer output'),
            '3.1 invalid-depth-state draw': (verify_public_gles31_invalid_depth_state_draw,
                                             'the invalid-depth-state framebuffer output'),
            '3.1 depth-always draw': (verify_public_gles31_depth_always_draw,
                                      'the depth-always framebuffer output'),
            '3.1 depth-never draw': (verify_public_gles31_depth_never_draw,
                                     'the depth-never framebuffer output'),
            '3.1 depth-notequal draw': (verify_public_gles31_depth_notequal_draw,
                                        'the depth-notequal framebuffer output'),
            '3.1 depth-gequal draw': (verify_public_gles31_depth_gequal_draw,
                                      'the depth-gequal framebuffer output'),
            '3.1 depth-lequal draw': (verify_public_gles31_depth_lequal_draw,
                                      'the depth-lequal framebuffer output'),
            '3.1 depth-equal draw': (verify_public_gles31_depth_equal_draw,
                                     'the depth-equal framebuffer output'),
            '3.1 depth-write-mask draw': (verify_public_gles31_depth_write_mask_draw,
                                          'the depth-write-mask framebuffer output'),
            '3.1 d24-translated-planes draw': (partial(verify_public_gles31_d24_depth_quantization_draw, translated=True),
                                                'the translated D24 planes framebuffer output'),
            '3.1 d24-depth-quantization draw': (verify_public_gles31_d24_depth_quantization_draw,
                                                'the d24-depth-quantization framebuffer output'),
            '3.1 color-mask draw': (verify_public_gles31_color_mask_draw,
                                    'the color-mask framebuffer output'),
            '3.1 color-mask-zero draw': (verify_public_gles31_color_mask_zero_draw,
                                         'the color-mask-zero framebuffer output'),
            '3.1 blend-minmax draw': (verify_public_gles31_blend_minmax_draw,
                                      'the blend-minmax framebuffer output'),
            '3.1 blend-dst-color draw': (verify_public_gles31_blend_dst_color_draw,
                                         'the blend-dst-color framebuffer output'),
            '3.1 blend-src-color draw': (verify_public_gles31_blend_src_color_draw,
                                         'the blend-src-color framebuffer output'),
            '3.1 blend-inv-src-color draw': (verify_public_gles31_blend_inv_src_color_draw,
                                             'the blend-inv-src-color framebuffer output'),
            '3.1 blend-dst-alpha draw': (verify_public_gles31_blend_dst_alpha_draw,
                                         'the blend-dst-alpha framebuffer output'),
            '3.1 blend-inv-dst-alpha draw': (verify_public_gles31_blend_inv_dst_alpha_draw,
                                             'the blend-inv-dst-alpha framebuffer output'),
            '3.1 blend-src-alpha-fract draw': (verify_public_gles31_blend_src_alpha_fract_draw,
                                               'the blend-src-alpha-fract framebuffer output'),
            '3.1 blend-alpha-subtract draw': (verify_public_gles31_blend_alpha_subtract_draw,
                                             'the blend-alpha-subtract framebuffer output'),
            '3.1 blend-reverse-alpha draw': (verify_public_gles31_blend_reverse_alpha_draw,
                                             'the blend-reverse-alpha framebuffer output'),
            '3.1 blend-inv-dst-color draw': (verify_public_gles31_blend_inv_dst_color_draw,
                                             'the blend-inv-dst-color framebuffer output'),
            '3.1 blend-cull draw': (verify_public_gles31_blend_cull_draw,
                                    'the blend-cull framebuffer output'),
            '3.1 blend-src-alpha-saturate draw': (verify_public_gles31_blend_src_alpha_saturate_draw,
                                                   'the blend-src-alpha-saturate framebuffer output'),
            '3.1 invalid-vertex-binding draw': (verify_public_gles31_invalid_vertex_binding_draw,
                                                'the invalid-vertex-binding framebuffer output'),
            '3.1 invalid-attribute-binding draw': (verify_public_gles31_invalid_attribute_binding_draw,
                                                   'the invalid-attribute-binding framebuffer output'),
            '3.1 invalid-attribute-state draw': (verify_public_gles31_invalid_attribute_state_draw,
                                                 'the invalid-attribute-state framebuffer output'),
            '3.1 additive-blend draw': (verify_public_gles31_additive_blend_draw,
                                        'the additive-blend framebuffer output'),
            '3.1 blend-separate draw': (verify_public_gles31_blend_separate_draw,
                                        'the blend-separate framebuffer output'),
            '3.1 blend-constant draw': (verify_public_gles31_blend_constant_draw,
                                        'the blend-constant framebuffer output'),
            '3.1 blend-color-clamp draw': (verify_public_gles31_blend_color_clamp_draw,
                                           'the blend-color-clamp framebuffer output'),
            '3.1 blend-color-clamp draw': (verify_public_gles31_blend_color_clamp_draw,
                                           'the blend-color-clamp framebuffer output'),
            '3.1 blend-constant-alpha draw': (verify_public_gles31_blend_constant_alpha_draw,
                                              'the blend-constant-alpha framebuffer output'),
            '3.1 blend-inv-constant-color draw': (verify_public_gles31_blend_inv_constant_color_draw,
                                                 'the blend-inv-constant-color framebuffer output'),
            '3.1 blend-inv-constant-alpha draw': (verify_public_gles31_blend_inv_constant_alpha_draw,
                                                 'the blend-inv-constant-alpha framebuffer output'),
            '3.1 blend-mask draw': (verify_public_gles31_blend_mask_draw,
                                    'the blend-mask framebuffer output'),
            '3.1 blend-subtract draw': (verify_public_gles31_blend_subtract_draw,
                                        'the blend-subtract framebuffer output'),
            '3.1 blend-depth draw': (verify_public_gles31_blend_depth_draw,
                                     'the blend-depth framebuffer output'),
            '3.1 blend-depth-scissor draw': (verify_public_gles31_blend_depth_scissor_draw,
                                             'the blend-depth-scissor framebuffer output'),
            '3.1 stencil-test draw': (verify_public_gles31_stencil_test_draw,
                                     'the stencil-test framebuffer output'),
            '3.1 stencil-always draw': (verify_public_gles31_stencil_always_draw,
                                       'the stencil-always framebuffer output'),
            '3.1 stencil-scissor draw': (verify_public_gles31_stencil_scissor_draw,
                                        'the stencil-scissor framebuffer output'),
            '3.1 stencil-lequal draw': (verify_public_gles31_stencil_lequal_draw,
                                       'the stencil-lequal framebuffer output'),
            '3.1 stencil-gequal draw': (verify_public_gles31_stencil_gequal_draw,
                                       'the stencil-gequal framebuffer output'),
            '3.1 stencil-greater draw': (verify_public_gles31_stencil_greater_draw,
                                        'the stencil-greater framebuffer output'),
            '3.1 stencil-less draw': (verify_public_gles31_stencil_less_draw,
                                     'the stencil-less framebuffer output'),
            '3.1 stencil-notequal draw': (verify_public_gles31_stencil_notequal_draw,
                                         'the stencil-notequal framebuffer output'),
            '3.1 invalid-stencil-state draw': (verify_public_gles31_invalid_stencil_state_draw,
                                             'the invalid-stencil-state framebuffer output'),
            '3.1 stencil-two-sided draw': (verify_public_gles31_stencil_two_sided_draw,
                                           'the stencil-two-sided framebuffer output'),
            '3.1 stencil-ops-wrap draw': (verify_public_gles31_stencil_ops_wrap_draw,
                                          'the stencil-ops-wrap framebuffer output'),
            '3.1 blend-stencil draw': (verify_public_gles31_blend_stencil_draw,
                                      'the blend-stencil framebuffer output'),
            '3.1 depth-stencil-combo draw': (verify_public_gles31_depth_stencil_combo_draw,
                                            'the depth-stencil-combo framebuffer output'),
            '3.1 blend-depth-stencil draw': (verify_public_gles31_blend_depth_stencil_draw,
                                             'the blend-depth-stencil framebuffer output'),
            '3.1 depth-stencil-scissor draw': (verify_public_gles31_depth_stencil_scissor_draw,
                                              'the depth-stencil-scissor framebuffer output'),
            '3.1 blend-alpha draw': (verify_public_gles31_blend_alpha_draw,
                                     'the blend-alpha framebuffer output'),
            '3.1 blend-reverse-subtract draw': (verify_public_gles31_blend_reverse_subtract_draw,
                                                'the blend-reverse-subtract framebuffer output'),
            '3.1 invalid-blend-state draw': (verify_public_gles31_invalid_blend_state_draw,
                                             'the invalid-blend-state framebuffer output'),
            '3.1 four-attachments draw': (verify_public_gles31_four_attachments_draw,
                                          'the four-attachment framebuffer output'),
            '3.1 four-attachments-scissor draw': (verify_public_gles31_four_attachments_scissor_draw,
                                                  'the four-attachment-scissor framebuffer output'),
            '3.1 four-attachments-blend-depth draw': (verify_public_gles31_four_attachments_blend_depth_draw,
                                                       'the four-attachment blend and depth framebuffer output'),
            '3.1 four-attachments-blend-depth-stencil draw': (verify_public_gles31_four_attachments_blend_depth_stencil_draw,
                                                               'the four-attachment blend-depth-stencil framebuffer output'),
            '3.1 four-attachments-blend-depth-scissor draw': (verify_public_gles31_four_attachments_blend_depth_scissor_draw,
                                                              'the four-attachment blend-depth-scissor framebuffer output'),
            '3.1 four-attachments-independent-blend draw': (verify_public_gles31_four_attachments_independent_blend_draw,
                                                             'the four-attachment independent-blend framebuffer output'),
            '3.1 four-attachments-independent-blend-depth-stencil draw':
                (verify_public_gles31_four_attachments_independent_blend_depth_stencil_draw,
                 'the four-attachment independent-blend-depth-stencil framebuffer output'),
            '3.1 shared-edge-clip draw': (verify_public_gles31_shared_edge_clip_draw,
                                          'six-plane clipping and shared-edge coverage at large W'),
            '3.1 shared-edge-clip-cw draw': (partial(verify_public_gles31_shared_edge_clip_draw, clockwise=True),
                                             'clockwise shared-edge coverage at small W'),
            '3.1 clip draw': (verify_public_gles31_clip_draw,
                              'the near/far clip framebuffer output'),
            '3.1 viewport-scissor-clip draw': (verify_public_gles31_viewport_scissor_clip_draw,
                                               'the viewport-scissor-clip framebuffer output'),
            '3.1 invalid-viewport-scissor draw': (verify_public_gles31_invalid_viewport_scissor_draw,
                                                  'the invalid-viewport-scissor framebuffer output'),
            '3.1 clip-state-combo draw': (verify_public_gles31_clip_state_combo_draw,
                                          'the clip-state-combo framebuffer output'),
            '3.1 line-guard-band draw': (partial(verify_public_gles31_line_clip_draw, guard=True),
                                          'the line guard-band framebuffer output'),
            '3.1 line-clip draw': (verify_public_gles31_line_clip_draw,
                                   'the near/far line-clip framebuffer output'),
            '3.1 clip-boundary draw': (verify_public_gles31_clip_boundary_draw,
                                       'the near/far clip-boundary framebuffer output'),
            '3.1 line-clip-varying draw': (verify_public_gles31_line_clip_varying_draw,
                                           'the near/far line-clip-varying framebuffer output'),
            '3.1 invalid-clip-state draw': (verify_public_gles31_invalid_clip_state_draw,
                                             'the invalid-clip-state framebuffer output'),
            '3.1 side-clip draw': (verify_public_gles31_side_clip_draw,
                                   'the side-clip framebuffer output'),
            '3.1 point-guard-band draw': (partial(verify_public_gles31_point_clip_draw, guard=True),
                                          'the point guard-band framebuffer output'),
            '3.1 point-clip draw': (verify_public_gles31_point_clip_draw,
                                    'the point-clip framebuffer output'),
            '3.1 perspective-clip draw': (verify_public_gles31_perspective_clip_draw,
                                          'the perspective-clip framebuffer output'),
            '3.1 perspective-extreme-varying draw': (verify_public_gles31_perspective_extreme_varying_draw,
                                                     'the perspective-extreme-varying framebuffer output'),
            '3.1 perspective-extreme-clip draw': (verify_public_gles31_perspective_extreme_clip_draw,
                                                  'the perspective-extreme-clip framebuffer output'),
            '3.1 clip-varying draw': (verify_public_gles31_clip_varying_draw,
                                      'the clip-varying framebuffer output'),
            '3.1 scissor-clear draw': (verify_public_gles31_scissor_clear_draw,
                                       'the scissor-clear framebuffer output'),
            '3.1 scissor-clear-empty draw': (verify_public_gles31_scissor_clear_empty_draw,
                                             'the scissor-clear-empty framebuffer output'),
            '3.1 scissor-outside-clear draw': (verify_public_gles31_scissor_outside_clear_draw,
                                               'the scissor-outside-clear framebuffer output'),
            '3.1 cull-front draw': (verify_public_gles31_cull_front_draw,
                                    'the cull-front framebuffer output'),
            '3.1 cull-front-cw draw': (verify_public_gles31_cull_front_cw_draw,
                                       'the cull-front-cw framebuffer output'),
            '3.1 invalid-cull-state draw': (verify_public_gles31_invalid_cull_state_draw,
                                            'the invalid-cull-state framebuffer output'),
            '3.1 cull-back draw': (verify_public_gles31_cull_back_draw,
                                   'the cull-back framebuffer output'),
            '3.1 cull-front-back draw': (verify_public_gles31_cull_front_back_draw,
                                         'the cull-front-back framebuffer output'),
            '3.1 flat-varying draw': (verify_public_gles31_flat_varying_draw,
                                      'the flat-varying framebuffer output'),
            '3.1 flat-multi draw': (verify_public_gles31_flat_multi_draw,
                                    'the flat-multi framebuffer output'),
            '3.1 flat-clip draw': (verify_public_gles31_flat_clip_draw,
                                   'the flat-clip framebuffer output'),
            '3.1 triangle-fan draw': (verify_public_gles31_triangle_fan_draw,
                                      'the triangle-fan framebuffer output'),
            '3.1 offset-attribute draw': (verify_public_gles31_offset_attribute_draw,
                                          'the offset-attribute framebuffer output'),
            '3.1 triangle-strip draw': (verify_public_gles31_triangle_strip_draw,
                                        'the triangle-strip framebuffer output'),
            '3.1 line-loop draw': (verify_public_gles31_line_loop_draw,
                                   'the line-loop framebuffer output'),
            '3.1 line-strip draw': (verify_public_gles31_line_strip_draw,
                                    'the line-strip framebuffer output'),
            '3.1 first-vertex draw': (verify_public_gles31_first_vertex_draw,
                                      'the first-vertex framebuffer output'),
            '3.1 facing-cull draw': (verify_public_gles31_facing_cull_draw,
                                     'the facing-cull framebuffer output'),
            '3.1 point draw': (verify_public_gles31_point_draw,
                               'the point framebuffer output'),
            '3.1 point-subpixel-boundary draw': (verify_public_gles31_point_subpixel_boundary_draw,
                                                 'the point-subpixel-boundary framebuffer output'),
            '3.1 point-size-clamp draw': (verify_public_gles31_point_size_clamp_draw,
                                          'the point-size-clamp framebuffer output'),
            '3.1 nan-point-size draw': (verify_public_gles31_nan_point_size_draw,
                                       'the nan-point-size framebuffer output'),
            '3.1 zero-point-size draw': (verify_public_gles31_zero_point_size_draw,
                                         'the zero-point-size framebuffer output'),
            '3.1 point-sizes draw': (verify_public_gles31_point_sizes_draw,
                                     'the point-sizes framebuffer output'),
            '3.1 point-max draw': (verify_public_gles31_point_max_draw,
                                   'the point-max framebuffer output'),
            'native ASTC': (verify_public_gles_astc_draw, 'original read-only compressed blocks'),
            'native ASTC block modes': (partial(verify_public_gles_astc_draw, block_modes=True),
                                        'general LDR blocks and both rejected block classes'),
            'native ASTC sRGB block modes': (partial(verify_public_gles_astc_draw, block_modes=True, srgb=True),
                                             'general sRGB LDR blocks and both rejected block classes'),
            'native ASTC subimage': (verify_public_gles_astc_draw, 'the retained and replaced compressed blocks'),
            'multisample texture fetch': (verify_public_gl_multisample_texture_fetch, 'original sample and layer reads'),
            'texture gather': (verify_public_gl_texture_gather, 'original gather and constant offset taps'),
            'combined texture targets': (verify_public_gl_combined_textures, 'original cube, multisample and border views'),
            '3.1 bounded textures': (partial(verify_public_gl_combined_textures, es31=True, bounded=True),
                                     'bounded vertex and fragment buffer views'),
            '3.1 combined textures': (partial(verify_public_gl_combined_textures, es31=True),
                                      'original buffer, multisample and border views'),
            'native ASTC linear': (partial(verify_public_gles_astc_draw, matrix=True), 'all fourteen linear compressed views'),
            'native ASTC sRGB': (partial(verify_public_gles_astc_draw, matrix=True, srgb=True), 'all fourteen sRGB compressed views'),
            'native ETC2/EAC': (partial(verify_public_gles_astc_draw, etc2=True), 'all ten original compressed views'),
        }[args.public_gles_textures]
        run(args, owner_profile=shared_profile, input_name='gl-vertex-inputs.json',
            source_paths=('{ipc}/original-vs.words', '{ipc}/original-fs.words'),
            verify_case=partial(verify_case, owner_profile=shared_profile),
            context=GALLIUM_SAMPLE_IDENTITY, gl_color_readback=not dual_stage_msaa,
            public_multisample='dual-stage' if dual_stage_msaa else None, public_gles_textures=args.public_gles_textures)
        api = 'OpenGL' if args.public_gles_textures in PUBLIC_DESKTOP_TEXTURE_CASES else 'OpenGL ES'
        print(f'Public {api} {args.public_gles_textures} matched {inputs}, all pixels, '
              'API readback and observed cleanup: PASS')
        return

    if args.public_gl_sample_rate or minimum:
        if args.program:
            parser.error('the OpenGL sample-rate draw uses its own programs')
        profile = shared_profile or SAMPLE_CENTER_COVERAGE_PROFILE
        samples = args.samples or 4
        if minimum:
            if samples != 4:
                parser.error('the GLES minimum sample test requires 4x attachments')
            sample_test = 'minimum-' + minimum
        else:
            sample_test = 'interpolation' if args.public_gl_sample_rate == 'gles-interpolation' else 'rate'
        run(args, owner_profile=profile, input_name='gl-vertex-inputs.json',
            source_paths=('{ipc}/original-vs.words', '{ipc}/original-fs.words'),
            verify_case=partial(verify_public_multisample_draw, sample_test=sample_test, samples=samples,
                                owner_profile=profile),
            context=GALLIUM_SAMPLE_IDENTITY, gl_color_readback=samples == 1,
            public_multisample=sample_test if samples > 1 else None,
            gles_sample_rate=gles_sample_rate)
        api = 'OpenGL ES' if gles_sample_rate else 'OpenGL'
        case = {'rate': 'sample shading', 'interpolation': 'interpolation',
                'minimum-zero': 'sample shading (minimum 0)',
                'minimum-half': 'sample shading (minimum 0.5)'}[sample_test]
        print(f'Public {api} {samples}x {case} matched shader inputs, color/depth images and API readback, '
              'with device retirement and context cleanup.')
        return

    if args.public_gl_depth_texture:
        if args.program or args.samples:
            parser.error('the GL depth texture case uses its own programs and sample count')
        profile = shared_profile or SAMPLE_CENTER_COVERAGE_PROFILE
        depth_rows = 1 if args.depth_texture_target == '1d' else 4
        depth_bits = args.depth_texture_bits or 16
        shadow_compare = args.shadow_compare or 'lequal'
        run(args, owner_profile=profile, input_name='gl-vertex-inputs.json',
            source_paths=('{ipc}/original-vs.words', '{ipc}/original-fs.words'),
            verify_case=partial(verify_gl_depth_texture_draw, owner_profile=profile, depth_rows=depth_rows,
                                depth_bits=depth_bits, shadow_compare=shadow_compare,
                                legacy_clamp=args.depth_texture_clamp, gles=args.gles_depth_texture),
            context=GALLIUM_SAMPLE_IDENTITY, depth_texture=True, depth_rows=depth_rows, depth_bits=depth_bits,
            shadow_compare=shadow_compare, legacy_clamp=args.depth_texture_clamp)
        sampling = 'linear filtering' if shadow_compare == 'none' else f'{shadow_compare.upper()} comparison'
        api = 'OpenGL ES 3.1' if args.gles_depth_texture else 'OpenGL'
        print(f'{api} D{depth_bits} rendering and {sampling} matched the original mip, pixels, '
              'both GNY2 completions and observed context cleanup on one DUT: PASS')
        return

    if args.public_gl_multisample:
        center = args.public_gl_multisample == 'center'
        polygon_offset = args.public_gl_multisample == 'polygon-offset'
        dither = args.public_gl_multisample in DITHER_CASES
        if dither and not shared_profile:
            parser.error('ordered dithering requires shared GSS7/GJP6 discovery')
        if args.program or (args.samples and ((not center and not polygon_offset) or args.samples == 1)):
            parser.error('public GL multisample uses its own programs and only the center and polygon-offset cases accept 2 or 4 samples')
        stencil = args.public_gl_multisample == 'stencil'
        textured = args.public_gl_multisample == 'textures'
        sample_count = args.samples or 4
        if shared_profile:
            profile = SAMPLE_JOINT_DITHER_PROFILE if dither else shared_profile
        else:
            profile = strict_json(regular(args.executor_qualification.absolute())).get('profile')
            require(profile == SAMPLE_CENTER_COVERAGE_PROFILE or (not center and profile == SAMPLE_RASTER_MASK_PROFILE),
                    'public GL multisample requires the exact raster mode on the qualified sample owner')
        run(args, owner_profile=profile, input_name='gl-vertex-inputs.json',
            source_paths=('{ipc}/original-vs.words', '{ipc}/original-fs.words'),
            verify_case=partial(verify_public_multisample_draw, stencil=stencil, center=center, textured=textured,
                                dither=(args.public_gl_multisample == 'dither-on') if dither else None,
                                polygon_offset=polygon_offset, samples=sample_count, owner_profile=profile),
            context=GALLIUM_SAMPLE_IDENTITY, public_multisample=args.public_gl_multisample)
        checked = 'color/depth/stencil samples' if stencil or center else 'color/depth samples'
        api = 'OpenGL ES' if polygon_offset or dither else 'OpenGL'
        print(f'Public {api} {sample_count}x {args.public_gl_multisample} draw and resolve matched coverage, '
              f'{checked}, pixel readback, '
              f'both GNY2 completions and observed context cleanup on one DUT: PASS')
        return

    uniform_blocks = args.public_gl_uniform_block_capacity
    indirect = args.gallium_indirect_draw or args.public_gl_indirect_draw
    instancing = indirect or args.public_gl_instancing
    mixed = args.public_gl_mixed_framebuffer
    if (args.public_gl_vertex_capacity or args.public_gl_draw_buffers or args.public_gl_varying_capacity or
            args.public_gl_default_uniform_capacity or uniform_blocks or instancing or mixed):
        if args.program or args.samples:
            parser.error('the public GL draw uses its own programs and sample count')
        profile = shared_profile or strict_json(regular(args.executor_qualification.absolute())).get('profile')
        require(profile in (SAMPLE_INTERPOLATION_PROFILE, SAMPLE_RASTER_MASK_PROFILE, SAMPLE_PIXEL_MASK_PROFILE,
                            SAMPLE_JOINT_GEOMETRY_PROFILE),
                'public GL capacity requires a guarded ordinary sample owner')
        color_count = 1 if args.public_gl_vertex_capacity or instancing else 4
        run(args, owner_profile=profile, input_name='gl-vertex-inputs.json',
            source_paths=('{ipc}/original-vs.words', '{ipc}/original-fs.words'),
            verify_case=partial(verify_gl_vertex_capacity, owner_profile=profile, color_count=color_count,
                                varying_capacity=args.public_gl_varying_capacity,
                                default_uniform_capacity=args.public_gl_default_uniform_capacity,
                                uniform_block_capacity=uniform_blocks, instancing=instancing,
                                mixed_framebuffer=mixed, indirect_draw=bool(indirect)),
            context=GALLIUM_SAMPLE_IDENTITY, gl_color_readback=True)
        if instancing:
            path = ('Public OpenGL indirect draw' if args.public_gl_indirect_draw else
                    'Gallium indirect draw' if indirect else 'Public GLES instancing')
            print(f'{path} ({instancing}) matched four instance IDs, RGBA8 pixels, '
                  'GNY2 and observed context cleanup: PASS')
            return
        if mixed:
            print('Public OpenGL mixed-size renderbuffers matched four original pitches, intersection pixels, '
                  'exterior guards, GNY2 and observed context cleanup: PASS')
            return
        varying = ', sixty-four perspective-interpolated components' if args.public_gl_varying_capacity else ''
        uniforms = ', both 4 KiB default uniform views' if args.public_gl_default_uniform_capacity else ''
        if uniform_blocks:
            uniforms = ', twenty-four 16 KiB uniform blocks and dynamic indexing in both stages'
        api = 'OpenGL' if uniform_blocks else 'GLES'
        print(f'Public {api} draw matched sixteen vertex bindings{varying}{uniforms}, pixels in {color_count} color targets, '
              'GNY2 and observed context cleanup: PASS')
        return

    if args.gallium_rendered_msaa:
        if not shared_profile or args.program or args.samples not in (2, 4):
            parser.error('rendered multisample array replay requires the shared Verilator model and --samples 2 or 4')
        run(args, owner_profile=shared_profile, input_name='gl-vertex-inputs.json',
            source_paths=('{ipc}/original-vs.words', '{ipc}/original-fs.words'),
            verify_case=partial(verify_gallium_rendered_msaa, owner_profile=shared_profile, samples=args.samples),
            context=GALLIUM_SAMPLE_IDENTITY, gallium_textures='rendered-msaa')
        print(f'Original Gallium {args.samples}x rendered multisample array matched both draws, '
              'interleaved and planar reads, and cleanup: PASS')
        return

    if args.gallium_rendered_cube_array:
        if not shared_profile or args.program or args.samples not in (None, 1):
            parser.error('rendered cube-array replay requires shared Verilator discovery and its own 1x draws')
        run(args, owner_profile=shared_profile, input_name='gl-vertex-inputs.json',
            source_paths=('{ipc}/original-vs.words', '{ipc}/original-fs.words'),
            verify_case=partial(verify_gallium_rendered_cube_array, owner_profile=shared_profile),
            context=GALLIUM_SAMPLE_IDENTITY, gallium_textures='rendered-cube-array')
        print('Original Gallium cube-array face matched both mips, read-only sampling, pixels and cleanup: PASS')
        return

    if (args.gallium_sampler_array or args.gallium_nested_sampler_array or
            args.gallium_special_textures or args.gallium_packed_stencil):
        if not shared_profile or args.program or args.samples not in (None, 1):
            parser.error('ordinary fragment textures require the shared Verilator model and their own 1x draw')
        if args.gallium_nested_sampler_array:
            index = args.gallium_nested_sampler_array
            verify_case = partial(verify_gallium_sampler_array, owner_profile=shared_profile, index=index, nested=True)
            fixture = 'sampler-array'
            name = f'nested sampler array slot {index}'
        elif args.gallium_sampler_array:
            index = 0 if args.gallium_sampler_array == 'first' else 15
            verify_case = partial(verify_gallium_sampler_array, owner_profile=shared_profile, index=index)
            fixture = 'sampler-array'
            name = f'sampler array index {index}'
        elif args.gallium_packed_stencil:
            verify_case = partial(verify_gallium_special_textures, owner_profile=shared_profile, packed_stencil=True)
            fixture = 'packed-stencil'
            name = 'packed depth and stencil views'
        else:
            verify_case = partial(verify_gallium_special_textures, owner_profile=shared_profile)
            fixture = 'special-textures'
            name = 'buffer, cube-array, multisample-array and runtime stencil border gathers'
        run(args, owner_profile=shared_profile, input_name='draw-inputs.json',
            source_paths=('{ipc}/original-vs.words', '{ipc}/original-fs.words'),
            verify_case=verify_case, context=GALLIUM_SAMPLE_IDENTITY, gallium_textures=fixture)
        print(f'Original Gallium {name} matched protected inputs, pixels and cleanup: PASS')
        return

    if args.gallium_extended_multiply or args.gallium_half_packing:
        if args.gallium_half_packing:
            operation, verify_case = 'half packing', verify_gallium_half_packing
        else:
            operation, verify_case = 'extended integer multiplication', verify_gallium_extended_multiply
        if not shared_profile or args.program or args.samples not in (None, 1):
            parser.error(f'{operation} requires the shared Verilator model and its own 1x draw')
        run(args, owner_profile=shared_profile, input_name='draw-inputs.json',
            source_paths=('{ipc}/original-vs.words', '{ipc}/original-fs.words'),
            verify_case=partial(verify_case, owner_profile=shared_profile),
            context=GALLIUM_SAMPLE_IDENTITY)
        print(f'Original ESSL {operation} matched sixteen RGBA32UI pixels, '
              'GNY2, guards and observed context cleanup: PASS')
        return

    if args.gallium_integer_arithmetic or args.gallium_integer_bitfields or args.gallium_normalized_packing:
        if args.gallium_integer_arithmetic:
            stage, case = args.gallium_integer_arithmetic
            cases, verify_case = GRAPHICS_ARITHMETIC_CASES, verify_gallium_arithmetic
            if shared_profile:
                shared_profile = SAMPLE_JOINT_RESOURCE_PROFILE
        elif args.gallium_normalized_packing:
            stage, case = args.gallium_normalized_packing
            cases, verify_case = NORMALIZED_PACKING_FORMATS, verify_gallium_normalized_packing
        else:
            stage, case = args.gallium_integer_bitfields
            cases, verify_case = GRAPHICS_BITFIELD_CASES, verify_gallium_bitfields
        if stage not in ('vertex', 'fragment') or case not in cases:
            parser.error('requires vertex or fragment and one of ' + ', '.join(cases))
        if not shared_profile or args.program or args.samples not in (None, 1):
            parser.error(f'{case} requires the shared Verilator model and its own 1x draw')
        run(args, owner_profile=shared_profile, input_name='draw-inputs.json',
            source_paths=('{ipc}/original-vs.words', '{ipc}/original-fs.words'),
            verify_case=partial(verify_case, owner_profile=shared_profile, stage=stage, case=case),
            context=GALLIUM_SAMPLE_IDENTITY)
        print(f'Original ESSL {stage} {case} matched sixteen RGBA32UI pixels, GNY2, guards and cleanup: PASS')
        return

    if args.gallium_sample_qualifiers or args.gallium_screen_linear:
        if args.program or not args.samples:
            parser.error('mixed interpolation requires --samples and the original Gallium producer')
        profile = shared_profile or strict_json(regular(args.executor_qualification.absolute())).get('profile')
        require(profile in (SAMPLE_INTERPOLATION_PROFILE, SAMPLE_RASTER_MASK_PROFILE, SAMPLE_PIXEL_MASK_PROFILE,
                            SAMPLE_JOINT_GEOMETRY_PROFILE),
                'mixed interpolation requires a qualified sample interpolation owner')
        run(args, owner_profile=profile, input_name='draw-inputs.json',
            source_paths=('{ipc}/original-vs.words', '{ipc}/original-fs.words'),
            verify_case=partial(verify_gallium_draw, qualifier_samples=args.samples, owner_profile=profile,
                                screen_linear=args.gallium_screen_linear),
            context=GALLIUM_SAMPLE_IDENTITY, screen_linear=args.gallium_screen_linear)
        kind = 'clipped screen-linear and perspective' if args.gallium_screen_linear else 'mixed'
        print(f'Original Gallium {args.samples}x {kind} interpolation matched both images, packed depth, '
              'GNY2, guards and observed context cleanup: PASS')
        return

    if args.gallium_resolve or draw:
        if args.program or args.samples:
            parser.error('ordinary Gallium replay uses the producer’s own case and sample count')
        if draw:
            profile = SAMPLE_RASTER_MASK_PROFILE if args.gallium_draw_mask else SAMPLE_INTERPOLATION_PROFILE
            if args.gallium_draw_pixel_mask or args.gallium_draw_discard:
                profile = SAMPLE_PIXEL_MASK_PROFILE
            run(args, owner_profile=shared_profile or profile, input_name='draw-inputs.json',
                source_paths=('{ipc}/original-vs.words', '{ipc}/original-fs.words'),
                verify_case=partial(verify_gallium_draw, masked=args.gallium_draw_mask,
                                    pixel_mask=args.gallium_draw_pixel_mask, discard=args.gallium_draw_discard,
                                    owner_profile=shared_profile),
                context=GALLIUM_SAMPLE_IDENTITY)
            print('Gallium indexed 4x draw matched sample coverage, both color targets, packed depth and cleanup: PASS')
        else:
            profile = shared_profile or strict_json(regular(args.executor_qualification.absolute())).get('profile')
            require(profile in (SAMPLE_INTERPOLATION_PROFILE, SAMPLE_RASTER_MASK_PROFILE, SAMPLE_PIXEL_MASK_PROFILE,
                                SAMPLE_JOINT_GEOMETRY_PROFILE),
                    'resolve requires a guarded ordinary Gallium sample owner')
            layout = 'first-resolve-inputs.json' if args.gallium_resolve in RGB_COLUMN_RESOLVES else 'resolve-inputs.json'
            run(args, owner_profile=profile, input_name=layout, source_paths=(),
                verify_case=partial(verify_gallium_resolve, case=args.gallium_resolve, owner_profile=profile),
                context=GALLIUM_SAMPLE_IDENTITY)
            print(f'Gallium {args.gallium_resolve} resolve matched all tiles, GNY2 and observed context cleanup: PASS')
        return
    if not args.program:
        parser.error('--program is required for sample shader replay')

    owner_profile=case_owner_profile(args.case)

    def verify_case(initial, returned, description, packets, capture_data, observed):
        original, = packets
        program(original, args.case)
        require(description.get('caseId') == args.case, 'live driver changed source case identity')
        require(args.samples is None or description.get('samples') == args.samples,
                'live driver changed the requested sample count')
        command_id, _, _ = capture(capture_data, observed, owner_profile=owner_profile)
        verify(initial, returned, description, original, capture_data, observed)
        return command_id

    run(args, owner_profile=owner_profile, input_name='sample-inputs.json',
        source_paths=(args.program,), verify_case=verify_case, context=(7, 8, 9))
    print('actual sample packet returned images, full GNY2, physical guards and observed context cleanup: PASS')


if __name__ == '__main__':
    main()
