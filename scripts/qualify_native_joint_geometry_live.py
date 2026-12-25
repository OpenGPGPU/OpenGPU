#!/usr/bin/env python3
import argparse
from contextlib import ExitStack
import fcntl
import os
from pathlib import Path
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import uuid

from build_native_flashsim import digest
from build_native_joint_geometry_live_producer import producer_sources
from compute_owner_oracle import verify_continued_memory
from compute_owner_protocol import strict_json, uint
from native_graphics_uniform_oracle import SparseMemory, require
from native_joint_geometry_live_oracle import (
    FRAGMENT_READ_FAULT, PATCH_REPLY_FAILURES, PATCH_REPLY_RECOVERY, PATCH_REPLY_SOURCES, READ_FAULT_MODES, RECORDS,
    RECOVERY_RECORDS, VERTEX_READ_FAULT, WRITE_FAULT_OFFSET, capture, cleanup_checked, geometry_read_line,
    original_records, owned_writable, paired_capture, patch_failure_mode, physical, profile_words, receipt_words,
    record_mode,
    reset_receipt, retired_receipt, verify_guards,
)
from native_joint_geometry_mesa_oracle import (
    ADVANCED_BLEND_EQUATIONS, BOUNDING_BOX_MODE, COMPRESSED_FORMAT_SET_COUNT, CONTEXT_SWITCH_RECORDS, DEFINED_OUTER_LEVEL_COUNTS, DYNAMIC_LEVEL_MODES,
    FRACTIONAL_COORDINATE_MODES, FULL_COORDINATE_SCISSOR_MODES,
    PAIRED_RECOVERY_CASES, PAIRED_RECOVERY_RECORDS, PATCH_ENDPOINT_RECORDS, PATCH_LAYOUTS, POINT_COORDINATE_MODES,
    QUAD_FAN_MODES, UNIFORM_REBIND_RECORDS, UNIFORM_RECOVERY_RECORDS,
    TESSELLATION_SPACING, TRIANGLE_FAN_MODES, UNIFORM_TARGETS, VERTEX_MUTATION_RECORDS, mesa_case, mesa_records,
    observe_context_mapping, protected_graph,
    verify_blend_continuation, verify_border_programs, verify_compressed_programs, verify_feedback_capture, verify_gather_programs,
    verify_geometry_continuation, verify_layered_programs, verify_mesa_images,
    verify_multisample_programs, verify_patch_variant_code, verify_sampler_array_programs, verify_shadow_gather_programs,
    verify_projective_programs, verify_stage_precision_programs, verify_texture_extent_programs,
)
from native_sample_graphics_controller import wait_cleanup
from native_sample_graphics_protocol import admission_bytes
from native_sample_owner_controller import atomic, regular, wait_file
from native_sample_owner_oracle import capture as sample_capture, verify_gallium_draw
from native_sample_owner_protocol import held_bytes as sample_held_bytes, profile_bytes, retired_bytes as sample_retired_bytes
from owner_process_lifetime import CleanupIncomplete, remove_container, stop_group
from owner_resource_contract import (SAMPLE_JOINT_GEOMETRY_PROFILE, SAMPLE_JOINT_DITHER_PROFILE,
                                     SAMPLE_JOINT_BUFFER_PROFILE, SAMPLE_JOINT_RESOURCE_PROFILE)
from prepare_joint_geometry_verilator import (
    DRIVER as VERILATOR_DRIVER, EXECUTOR as VERILATOR_EXECUTOR, GENERATION as VERILATOR_GENERATION,
    INCLUDES as VERILATOR_INCLUDES, LOCK as VERILATOR_LOCK, PREFIX, TOP, bounded, check_source,
)
from qualify_native_joint_live import build_executor, driver_qualification
from qualify_native_product_compiled import tree_hashes
from test_native_joint import source_inputs

ROOT = Path(__file__).resolve().parents[1]
IMAGE = 'sha256:cc860b33283c55bb906f73dbe48621b6dbb4dcce6d65098f7f29550e49459d72'
PRODUCER_SUCCESS = ('SYNTHETIC_PRIVATE_GEOMETRY_DUT_CLEANUP records=3 domains=isoline,triangle,quad '
                    'originalMesa=false held=retired resetCount=1')
PRODUCER_RECOVERY_SUCCESS = ('SYNTHETIC_PRIVATE_GEOMETRY_RECOVERY_DUT_CLEANUP records=15 '
                             'domains=isoline,triangle,quad originalMesa=false held=retired resetCount=1')

MESA_PRODUCER_SUCCESS = 'ORIGINAL_MESA_PRIVATE_GEOMETRY_DUT_CLEANUP records=3 domains=isoline,triangle,quad'
MESA_RECOVERY_SUCCESS = ('ORIGINAL_MESA_PRIVATE_GEOMETRY_UNIFORM_RECOVERY_DUT_CLEANUP '
                         'records=27 domains=isoline,triangle,quad')
MESA_REBIND_SUCCESS = ('ORIGINAL_MESA_PRIVATE_GEOMETRY_UNIFORM_REBIND_DUT_CLEANUP '
                       'records=6 domains=isoline,triangle,quad')
MESA_MUTATION_SUCCESS = ('ORIGINAL_MESA_PRIVATE_GEOMETRY_VERTEX_MUTATION_DUT_CLEANUP '
                         'records=6 domains=isoline,triangle,quad')
MESA_PAIR_SUCCESS = ('ORIGINAL_MESA_PRIVATE_GEOMETRY_PAIRED_DUT_CLEANUP '
                     'records=3 domains=isoline,triangle,quad')
MESA_INSTANCE_SUCCESS = ('ORIGINAL_MESA_PRIVATE_GEOMETRY_INSTANCE_DIVISOR_DUT_CLEANUP '
                         'records=3 domains=isoline,triangle,quad')
MESA_ATTRIBUTE_SUCCESS = ('ORIGINAL_MESA_PRIVATE_GEOMETRY_ATTRIBUTE_CAPACITY_DUT_CLEANUP '
                          'records=3 domains=isoline,triangle,quad')
MESA_MASK_SUCCESS = ('ORIGINAL_MESA_PRIVATE_GEOMETRY_PIXEL_MASK_DUT_CLEANUP '
                     'records=3 domains=isoline,triangle,quad')
MESA_TEXTURE_SUCCESS = ('ORIGINAL_MESA_PRIVATE_GEOMETRY_CHECKED_TEXTURE_DUT_CLEANUP '
                        'records=3 domains=isoline,triangle,quad')
MESA_BUFFER_TEXTURE_SUCCESS = ('ORIGINAL_MESA_PRIVATE_GEOMETRY_BUFFER_TEXTURE_DUT_CLEANUP '
                               'records=3 domains=isoline,triangle,quad')
MESA_LAYERED_TEXTURE_SUCCESS = ('ORIGINAL_MESA_PRIVATE_GEOMETRY_LAYERED_TEXTURE_DUT_CLEANUP '
                                'records=3 domains=isoline,triangle,quad')
MESA_MULTISAMPLE_TEXTURE_SUCCESS = ('ORIGINAL_MESA_PRIVATE_GEOMETRY_MULTISAMPLE_TEXTURE_DUT_CLEANUP '
                                    'records=3 domains=isoline,triangle,quad')
MESA_BORDER_TEXTURE_SUCCESS = ('ORIGINAL_MESA_PRIVATE_GEOMETRY_BORDER_TEXTURE_DUT_CLEANUP '
                               'records=3 domains=isoline,triangle,quad')
MESA_SAMPLER_ARRAY_SUCCESS = ('ORIGINAL_MESA_PRIVATE_GEOMETRY_SAMPLER_ARRAY_DUT_CLEANUP '
                              'records=3 domains=isoline,triangle,quad')
MESA_DOMAINS = ('isoline', 'triangle', 'quad')
MESA_PATCH_SUCCESS = {recipe: f'ORIGINAL_MESA_PRIVATE_GEOMETRY_{recipe.upper()}_PATCH_DUT_CLEANUP '
                      'records=3 domains=isoline,triangle,quad' for recipe in PATCH_LAYOUTS}
MESA_PATCH_ENDPOINT_SUCCESS = ('ORIGINAL_MESA_PRIVATE_GEOMETRY_PATCH_ENDPOINTS_DUT_CLEANUP '
                               'records=9 domains=isoline,triangle,quad')
MESA_CONTEXT_SWITCH_SUCCESS = ('ORIGINAL_MESA_PRIVATE_GEOMETRY_CONTEXT_SWITCH_DUT_CLEANUP '
                               f'records={CONTEXT_SWITCH_RECORDS} domains=isoline,triangle,quad')
MESA_PAIRED_RECOVERY_SUCCESS = ('ORIGINAL_MESA_PRIVATE_GEOMETRY_PAIRED_RECOVERY_DUT_CLEANUP '
                                 f'records={PAIRED_RECOVERY_RECORDS} domains=isoline,triangle,quad')
MESA_READ_FAULT_MODES = {'vs': VERTEX_READ_FAULT, 'fs': FRAGMENT_READ_FAULT}
MESA_RECOVERY_OPTIONS = {'vs': '--vertex-uniform-recovery', 'fs': '--fragment-uniform-recovery'}


def docker_command(directory, name, timeout, recovery=False, *, mesa_root=None, bounded_draw=False, short_uniforms=False, uniform_recovery=False,
                   uniform_stage='gs', vertex_mutation=False, patch_recipe=None, paired=False,
                   instance_divisor=False, pixel_mask=False, gjp3_profile=False, gjp4_profile=False,
                   ordinary_domain=None, feedback_capture=False, feedback_append=False, attribute_capacity=False,
                   uniform_rebind=False, patch_endpoints=False, cross_context=False, hold_companion_read=False,
                   tessellation_mode=None, paired_recovery=False, patch_failure=None, ordinary_index_bytes=1,
                   ordinary_two_patches=False, instanced_patches=False, full_input_patch=False,
                   checked_textures=False, buffer_textures=False, gather_textures=False, layered_textures=False,
                   multisample_textures=False, border_textures=False, sampler_arrays=False, shadow_gather_textures=False,
                   compressed_textures=False, compressed_read_fault=False, compressed_recovery=False, compressed_format_set=None,
                   indexed_blend=False, advanced_blend=None, advanced_srgb=False, advanced_barrier=False,
                   producer_memory_mib=None, projective_textures=False, volume_textures=False,
                   projective_shadow_textures=False, wide_raster_shape=None, polygon_offset=False, texture_extents=False,
                   varying_capacity=False, joint_then_sample=False, joint_sample_inputs=False, joint_dither=None,
                   joint_alpha_to_coverage=False,
                   attachmentless_sample_mode=None, ordinary_gs_draw=False, stage_precision=False, precision_recovery=False,
                   volume_recovery=False, cancel_held_read=False):
    require(patch_recipe is None or (mesa_root is not None and patch_recipe in PATCH_LAYOUTS),
            'invalid original Mesa patch recipe')
    if producer_memory_mib is None:
        producer_memory_mib = 6144 if mesa_root is not None else 768
    require(type(producer_memory_mib) is int and producer_memory_mib > 0, 'invalid producer memory limit')
    command = ['docker', 'run', '--rm', '--init', '--pull=never', f'--memory={producer_memory_mib}m',
               f'--memory-swap={producer_memory_mib}m', '--cpus=1', '--network=none', '--read-only', '--name', name,
               '-v', f'{ROOT}:/joint-src:ro', '-v', f'{directory}:/joint-out:rw', '-w', '/joint-src']
    environment = dict(TMPDIR='/joint-out', PYTHONDONTWRITEBYTECODE='1',
                       OPENGPU_NATIVE_HOST_TIMEOUT=str(timeout),
                       ASAN_OPTIONS='detect_leaks=0:halt_on_error=1',
                       UBSAN_OPTIONS='halt_on_error=1:print_stacktrace=1')
    if bounded_draw:
        environment['OPENGPU_TEST_JOINT_BOUNDED_DRAW'] = '1'
    if short_uniforms:
        environment['OPENGPU_TEST_JOINT_SHORT_UNIFORMS'] = '1'
    if tessellation_mode in FULL_COORDINATE_SCISSOR_MODES:
        environment['OPENGPU_TEST_FULL_COORDINATE_SCISSOR'] = '1'
    if tessellation_mode in DYNAMIC_LEVEL_MODES:
        environment['OPENGPU_TEST_TESS_LEVEL_INDEX'] = str(DYNAMIC_LEVEL_MODES[tessellation_mode])
    if instanced_patches:
        environment['OPENGPU_TEST_INSTANCED_PATCHES'] = '1'
    if volume_recovery:
        environment['OPENGPU_TEST_VOLUME_READ_FAULT_RECOVERY'] = '1'
    if precision_recovery:
        environment['OPENGPU_TEST_PRECISION_READ_FAULT_RECOVERY'] = '1'
    if cancel_held_read:
        require(sum((compressed_recovery, precision_recovery, volume_recovery)) == 1,
                'cancellation requires one read recovery recipe')
        environment['OPENGPU_TEST_CANCEL_HELD_READ'] = '1'
    if compressed_read_fault:
        environment['OPENGPU_TEST_COMPRESSED_READ_FAULT'] = '1'
    if compressed_recovery:
        environment['OPENGPU_TEST_COMPRESSED_READ_FAULT_RECOVERY'] = '1'
    if compressed_format_set is not None:
        environment['OPENGPU_TEST_COMPRESSED_FORMAT_SET'] = str(compressed_format_set)
    if wide_raster_shape:
        environment['OPENGPU_TEST_WIDE_RASTER_SHAPE'] = wide_raster_shape
    if polygon_offset:
        environment['OPENGPU_TEST_POLYGON_OFFSET'] = '1'
    if ordinary_two_patches:
        environment['OPENGPU_TEST_ORDINARY_TWO_PATCHES'] = '1'
    if ordinary_index_bytes != 1:
        environment['OPENGPU_TEST_PATCH_INDEX_BYTES'] = str(ordinary_index_bytes)
    if advanced_blend:
        environment['OPENGPU_TEST_ADVANCED_BLEND_EQUATION'] = str(ADVANCED_BLEND_EQUATIONS.index(advanced_blend))
        if advanced_srgb:
            environment['OPENGPU_TEST_ADVANCED_BLEND_SRGB'] = '1'
        if advanced_barrier:
            environment['OPENGPU_TEST_ADVANCED_BLEND_BARRIER'] = '1'
    if joint_then_sample:
        environment['OPENGPU_TEST_JOINT_THEN_SAMPLE'] = '1'
    if joint_sample_inputs:
        environment['OPENGPU_TEST_JOINT_SAMPLE_INPUTS'] = 'minimum' if joint_sample_inputs == 'minimum' else 'qualifiers'
    if joint_dither is not None:
        environment['OPENGPU_TEST_JOINT_DITHER'] = joint_dither
    if joint_alpha_to_coverage:
        environment['OPENGPU_TEST_JOINT_ALPHA_TO_COVERAGE'] = '1'
    if indexed_blend == 'signed':
        environment['OPENGPU_TEST_JOINT_SIGNED_MRT'] = '1'
    if mesa_root is not None:
        dependencies = mesa_root / 'depends'
        mesa, build, sdk = (dependencies / path for path in ('mesa', 'mesa-build', 'aarch64-root'))
        for path in (mesa, build, sdk):
            command.extend(('-v', f'{path}:{path}:ro'))
        environment.update(OPENGPU_MESA_DIR=mesa, OPENGPU_MESA_BUILD=build, OPENGPU_DRM_INCLUDE=sdk / 'include',
                           LD_LIBRARY_PATH=sdk / 'lib', OPENGPU_MESA_LINK_LIBS=f'-l:libz.so.1 {sdk}/lib/libexpat.so.1.6.7')
    for key, value in environment.items():
        command.extend(('-e', f'{key}={value}'))
    recipe = ('python3 -B scripts/build_native_joint_geometry_live_producer.py --sanitize '
              '--build /joint-out/build && exec /joint-out/build/native-joint-geometry '
              '/joint-out/profile.bin /joint-out/session')
    if mesa_root is not None:
        build_recipe = 'python3 -B scripts/test_native_five.py --joint-geometry-producer --sanitize --build /joint-out/build'
        if vertex_mutation:
            build_recipe += ' --geometry-vertex-mutation'
        if patch_recipe:
            build_recipe += f' --geometry-{patch_recipe}-patch'
        if patch_endpoints:
            build_recipe += ' --geometry-patch-endpoints'
        if full_input_patch:
            build_recipe += ' --geometry-full-input-patch'
        if tessellation_mode is not None:
            build_recipe += f' --geometry-tessellation-mode {tessellation_mode}'
        if pixel_mask:
            build_recipe += ' --geometry-pixel-mask'
        if indexed_blend:
            build_recipe += ' --geometry-indexed-blend'
            if indexed_blend == 'signed':
                build_recipe += ' signed'
        elif advanced_blend:
            build_recipe += f' --geometry-advanced-blend {advanced_blend}'
            if joint_sample_inputs:
                build_recipe += ' --geometry-joint-sample-inputs ' + environment['OPENGPU_TEST_JOINT_SAMPLE_INPUTS']
        elif buffer_textures:
            build_recipe += ' --geometry-buffer-textures'
            if stage_precision:
                build_recipe += ' --geometry-stage-precision'
        elif volume_textures:
            volume_mode = {'offset': 'offsets', 'gradient': 'gradients', True: 'textures'}[volume_textures]
            build_recipe += ' --geometry-volume-' + volume_mode
        elif projective_textures:
            build_recipe += ' --geometry-projective-textures'
        elif projective_shadow_textures:
            build_recipe += ' --geometry-projective-shadow-textures'
        elif gather_textures:
            build_recipe += ' --geometry-gather-textures'
        elif compressed_textures:
            build_recipe += ' --geometry-compressed-textures'
            if compressed_format_set is not None:
                build_recipe += ' --geometry-compressed-format-matrix'
        elif shadow_gather_textures:
            build_recipe += ' --geometry-shadow-gather-textures'
        elif layered_textures:
            build_recipe += ' --geometry-layered-textures'
        elif texture_extents:
            build_recipe += ' --geometry-volume-extent' if texture_extents == 'volume' else ' --geometry-texture-extents'
        elif multisample_textures:
            build_recipe += ' --geometry-multisample-textures'
        elif border_textures:
            build_recipe += ' --geometry-border-textures'
        elif varying_capacity:
            build_recipe += ' --geometry-varying-capacity'
        elif sampler_arrays:
            build_recipe += ' --geometry-sampler-arrays'
        elif checked_textures:
            build_recipe += ' --geometry-checked-textures'
        if attribute_capacity:
            build_recipe += ' --geometry-attribute-capacity'
        if feedback_capture:
            build_recipe += ' --geometry-feedback'
        if uniform_rebind:
            build_recipe += ' --geometry-uniform-rebind'
        recipe = (build_recipe + ' && exec /joint-out/build/native-five-geometry '
                  '/joint-out/build/sources /joint-out/profile.bin /joint-out/session')
    if recovery:
        recipe += ' --recovery'
    if uniform_recovery:
        recipe += ' ' + MESA_RECOVERY_OPTIONS.get(uniform_stage, '--uniform-recovery')
    if uniform_rebind:
        recipe += ' --uniform-rebind'
    if vertex_mutation:
        recipe += ' --vertex-mutation'
    if cross_context:
        recipe += f' --cross-context-{patch_recipe}-patch-endpoints'
    elif patch_recipe and ordinary_domain is None:
        recipe += f' --{"paired-" if paired else ""}{patch_recipe}-patch'
        if patch_endpoints:
            recipe += '-endpoints'
    elif paired:
        recipe += ' --paired'
    if instance_divisor:
        recipe += ' --instance-divisor'
    if attribute_capacity and ordinary_domain is None:
        recipe += ' --attribute-capacity'
    if attachmentless_sample_mode is not None:
        recipe += f' --attachmentless-patch-sample-mode-{attachmentless_sample_mode}'
    elif ordinary_domain is not None:
        if feedback_capture:
            operation = 'feedback-append' if feedback_append else 'feedback-live'
        elif indexed_blend:
            operation = 'ordinary-indexed-blend'
        elif advanced_blend:
            operation = 'ordinary-advanced-blend'
        elif varying_capacity:
            operation = 'ordinary-varying-capacity'
        elif sampler_arrays:
            operation = 'ordinary-sampler-array-attributes' if attribute_capacity else 'ordinary-sampler-arrays'
        elif buffer_textures:
            operation = 'ordinary-buffer-textures'
        elif multisample_textures:
            operation = 'ordinary-multisample-textures'
        elif layered_textures:
            operation = 'ordinary-layered-textures'
        elif texture_extents:
            operation = 'ordinary-volume-extent' if texture_extents == 'volume' else 'ordinary-texture-extents'
        elif volume_textures:
            operation = 'ordinary-volume-textures'
        elif projective_shadow_textures:
            operation = 'ordinary-projective-shadow-textures'
        elif gather_textures:
            operation = 'ordinary-gather-textures'
        elif compressed_textures:
            operation = 'ordinary-compressed-textures'
        elif shadow_gather_textures:
            operation = 'ordinary-shadow-gather-textures'
        elif border_textures:
            operation = 'ordinary-border-textures'
        elif patch_recipe:
            operation = f'ordinary-{patch_recipe}-patch'
            if attribute_capacity:
                operation += '-attributes'
        elif ordinary_gs_draw:
            operation = 'ordinary-gs-draw'
        else:
            operation = 'ordinary-attribute-capacity' if attribute_capacity else 'ordinary-draw'
        recipe += f' --{operation}'
        if texture_extents != 'volume' and not varying_capacity:
            recipe += f'-{ordinary_domain}'
    elif buffer_textures:
        recipe += ' --buffer-textures'
    elif gather_textures:
        recipe += ' --gather-textures'
    elif layered_textures:
        recipe += ' --layered-textures'
    elif multisample_textures:
        recipe += ' --multisample-textures'
    elif border_textures:
        recipe += ' --border-textures'
    elif sampler_arrays:
        recipe += ' --sampler-arrays'
    elif checked_textures:
        recipe += ' --checked-textures'
    elif pixel_mask:
        recipe += ' --pixel-mask'
    if gjp4_profile:
        recipe += ' --gjp4-profile'
    elif gjp3_profile:
        recipe += ' --gjp3-profile'
    if hold_companion_read:
        recipe += ' --hold-companion-read'
    if paired_recovery:
        recipe += ' --paired-recovery'
    if patch_failure:
        require(patch_failure in PATCH_REPLY_FAILURES, 'unknown patch reply failure recipe')
        recipe += ' --' + patch_failure
    return [*command, IMAGE, '/bin/bash', '-ec', recipe]


def check_inputs(identities):
    for path, expected in identities.items():
        if digest(regular(path)) != expected:
            raise ValueError(f'geometry qualification input changed: {path}')


def verilator_qualification(build, rtl, *, require_advanced_blend=False, ordered_dither=False,
                            fragment_buffers=False, resource_bounds=False):
    receipt_path = regular(build / 'executor.json')
    generation_path = regular(build / 'generation.json')
    profile_path = regular(build / 'profile.json')
    executable = regular(build / 'model' / 'native_product_driver')
    receipt = strict_json(receipt_path)
    generation = strict_json(generation_path)
    revision = generation.get('head', '')
    advanced_blend = generation.get('advanced_blend', False)
    sample_transport = generation.get('sample_transport', False)
    joint_sample_inputs = generation.get('joint_sample_inputs', False)
    require(type(ordered_dither) is bool and generation.get('ordered_dither', False) is ordered_dither and
            (not ordered_dither or joint_sample_inputs is True), 'wrong ordered dither model selection')
    require(type(resource_bounds) is bool and generation.get('resource_bounds', False) is resource_bounds and
            (not resource_bounds or fragment_buffers), 'wrong resource bounds model selection')
    require(type(fragment_buffers) is bool and generation.get('fragment_buffers', False) is fragment_buffers and
            (not fragment_buffers or ordered_dither), 'wrong fragment buffer model selection')
    require(receipt.get('schema') == VERILATOR_EXECUTOR and
            receipt.get('backend') == 'verilator' and receipt.get('head') == revision and
            generation.get('schema') == VERILATOR_GENERATION and
            generation.get('top') == TOP and generation.get('rtl') == str(rtl) and
            type(advanced_blend) is bool and type(sample_transport) is bool and type(joint_sample_inputs) is bool and
            (not joint_sample_inputs or sample_transport) and
            (not sample_transport or advanced_blend) and
            receipt.get('executable') == str(executable), 'wrong GJP5 Verilator build')
    require(not require_advanced_blend or advanced_blend, 'advanced blend draw requires a GAB1 GJP5 model')

    check_source(revision)
    driver_inputs = {
        ROOT / name: digest(regular(ROOT / name)) for name in (*VERILATOR_DRIVER, *VERILATOR_INCLUDES)
    }
    recorded_driver = generation.get('driver_sha256')
    require(type(recorded_driver) is dict, 'missing Verilator native owner driver sources')
    main_driver = Path(VERILATOR_DRIVER[0]).parts
    origins = [path.parents[len(main_driver) - 1] for name in recorded_driver
               if (path := Path(name)).is_absolute() and path.parts[-len(main_driver):] == main_driver]
    require(len(origins) == 1, 'invalid Verilator driver source root')
    build_drivers = {origins[0] / name: driver_inputs[ROOT / name] for name in VERILATOR_DRIVER}
    require(recorded_driver == {str(path): expected for path, expected in build_drivers.items()} and
            all(path.resolve() == path for path in build_drivers),
            'Verilator model used different native owner driver sources')
    require(generation.get('rtl_sha256') == tree_hashes(rtl), 'Verilator used different GJP5 RTL')

    model = build / 'model'
    generated = generation.get('model_sha256')
    require(isinstance(generated, dict) and f'{PREFIX}.h' in generated and f'{PREFIX}.mk' in generated and
            any(name.endswith('.cpp') for name in generated), 'incomplete generated Verilator model')
    for name, expected in generated.items():
        path = model / name
        require(path.is_relative_to(model) and path.resolve() == path and digest(regular(path)) == expected,
                'generated Verilator source changed: ' + name)

    inputs = driver_inputs | build_drivers | {
        receipt_path: digest(receipt_path), generation_path: receipt.get('generation_sha256'),
        profile_path: receipt.get('profile_sha256'), executable: receipt.get('executable_sha256'),
    }
    if sample_transport:
        sample_path = regular(build / 'sample-profile.json')
        inputs[sample_path] = receipt.get('sample_profile_sha256')
    check_inputs(inputs)
    checked = profile_words(strict_json(profile_path), checked_textures=True, advanced_blend=advanced_blend,
                            sample_transport=sample_transport, joint_sample_inputs=joint_sample_inputs,
                            ordered_dither=ordered_dither, fragment_buffers=fragment_buffers, resource_bounds=resource_bounds)
    if sample_transport:
        sample = strict_json(sample_path)
        owner = (SAMPLE_JOINT_RESOURCE_PROFILE if resource_bounds else
                     SAMPLE_JOINT_BUFFER_PROFILE if fragment_buffers else
                 SAMPLE_JOINT_DITHER_PROFILE if ordered_dither else SAMPLE_JOINT_GEOMETRY_PROFILE)
        profile_bytes(sample, owner_profile=owner)
        require(tuple((row['address'], row['value']) for row in sample['registers']) == checked.registers,
                'joint and sample probes observed different auxiliary registers')
    return executable, inputs, advanced_blend, sample_transport


def verilator_link_inputs(build):
    model = build / 'model'
    root_lines = [line.split('=', 1)[1].strip() for line in regular(model / f'{PREFIX}.mk').read_text().splitlines()
                  if line.startswith('VERILATOR_ROOT =')]
    require(len(root_lines) == 1, 'missing Verilator kit path from the authenticated model')
    include = Path(root_lines[0]) / 'include'
    regular(include / 'verilated.h')
    objects = [regular(model / name) for name in (f'{PREFIX}__ALL.a', 'verilated.o', 'verilated_dpi.o',
                                                  'verilated_threads.o')]
    return include, objects


def link_verilator_program(build, directory, identities, *, name, source, extra=()):
    model = build / 'model'
    include, objects = verilator_link_inputs(build)
    compile_inputs = {path: digest(regular(path)) for path in (source, *objects)}
    binary = directory / name
    flags = ['-Wl,-ld_classic'] if sys.platform == 'darwin' else []
    bounded(['c++', '-std=c++17', '-O1', '-pthread', '-I', str(model), '-I', str(include), '-I',
             str(include / 'vltstd'), *extra, str(source), *map(str, objects), *flags, '-o', str(binary)],
            8192, 600, directory / (name + '-build.log'))
    check_inputs(compile_inputs)
    identities.update(compile_inputs)
    identities[binary] = digest(regular(binary))
    return binary


def observe_graphics_capabilities(build, directory, identities, *, kind='texture-formats'):
    option, magic, words = {
        'texture-formats': ([], b'OGGTF001', 8),
        'fragment-input': (['--screen-linear'], b'OGGFI001', 4),
        'fixed-depth-filtering': (['--fixed-depth-filtering'], b'OGGTO001', 24),
        'indexed-blend': (['--indexed-blend'], b'OGGDB001', 8),
        'raster': (['--raster'], b'OGGRI001', 8),
    }[kind]
    name = kind + '-probe'
    binary = link_verilator_program(build, directory, identities, name=name,
                                    source=ROOT / 'scripts/probe_gjp5_texture_formats.cpp')
    packet = directory / (kind + '.bin')
    bounded([str(binary), str(packet), *option], 4096, 180, directory / (name + '.log'))
    data = regular(packet).read_bytes()
    require(data[:8] == magic and len(data) == 8 + 4 * words, 'invalid observed graphics capability packet')
    identities[packet] = digest(packet)
    return data


def observe_es32_capabilities(build, directory, identities):
    """Supply both capability tables used by Mesa's indexed blend and copy gates."""
    return b''.join(observe_graphics_capabilities(build, directory, identities, kind=kind)
                    for kind in ('texture-formats', 'indexed-blend'))


def check_producer_build(directory, identities, *, sanitize=True, mesa=False, vertex_mutation=False,
                         patch_endpoints=False):
    receipt = strict_json(regular(directory / 'build/producer-build.json'))
    producer = 'mesa' if mesa else 'synthetic'
    require(receipt.get('schema') == f'opengpu-{producer}-joint-geometry-producer-build-v1' and
            receipt.get('sanitize') is sanitize, 'wrong geometry producer build')
    inputs = source_inputs() if mesa else producer_sources()
    sources = {path.relative_to(ROOT).as_posix(): digest(path) for path in inputs}
    recorded = receipt.get('sources')
    require(type(recorded) is dict and all(recorded.get(name) == value for name, value in sources.items()),
            'geometry producer build used different sources')
    bound = {}
    for name, value in recorded.items():
        require(type(name) is str and not Path(name).is_absolute() and '..' not in Path(name).parts,
                'invalid geometry producer source path')
        path = regular(ROOT / name)
        require(type(value) is str and digest(path) == value, 'geometry producer dependency changed')
        bound[path] = value
    if mesa:
        es = receipt.get('essl')
        names = {f'domain-{domain}.{stage}' for domain in range(RECORDS)
                 for stage in ('vert', 'tesc', 'tese', 'geom', 'frag')}
        if vertex_mutation:
            names.update(f'domain-{domain}-mutated.vert' for domain in range(RECORDS))
        if patch_endpoints:
            names.update(f'domain-{domain}-mutated.tese' for domain in range(RECORDS))
        require(type(es) is dict and set(es) == names, 'Mesa producer is missing original ESSL sources')
        for name, value in es.items():
            path = regular(directory / 'build/sources' / name)
            require(digest(path) == value, 'original ESSL source changed')
            bound[path] = value
    executable = regular(directory / 'build' / ('native-five-geometry' if mesa else 'native-joint-geometry'))
    require(receipt.get('executable_sha256') == digest(executable), 'geometry producer binary changed')
    identities.update(bound)
    identities.update({path: digest(path) for path in
                       (directory / 'build/producer-build.json', executable)})


def exchange_followup_sample(session, results, bridge, running, profile, identities, timeout,
                             previous, satp, first_command, identity):
    stem = 'record-1'
    upload = session / (stem + '.append.memory')
    mappings = session / (stem + '.append.ptes')
    packet = session / (stem + '.capture')
    layout = session / 'draw-inputs.json'
    programs = (session / 'original-vs.words', session / 'original-fs.words')
    baseline = results / (stem + '.before.memory')
    for path in (upload, mappings, packet, layout, baseline, *programs):
        wait_file(path, bridge, running, timeout)
        identities[path] = digest(regular(path))
    data, description = packet.read_bytes(), strict_json(layout)
    sources = tuple(path.read_bytes() for path in programs)
    owner = SAMPLE_JOINT_GEOMETRY_PROFILE
    command, regs, writable = sample_capture(data, profile, owner_profile=owner)
    require(command != first_command and regs[0x14c] == regs[0x150] == satp,
            'follow-up sample capture changed its Sv32 context or reused the joint command')
    with SparseMemory(previous) as old, SparseMemory(upload) as added, SparseMemory(baseline) as before:
        verify_continued_memory(old, added, before, mappings.read_bytes(), satp)
        require(all(start >= added.ranges[0][0] for start, _ in writable),
                'follow-up sample draw acquired write authority over the retired draw')
        verify_gallium_draw(before, None, description, sources, data, profile,
                            qualifier_samples=4, owner_profile=owner, identity=identity)
    check_inputs(identities)
    atomic(session / (stem + '.admit'), admission_bytes(data))

    held_path = session / (stem + '.held.json')
    wait_file(held_path, bridge, running, timeout)
    held = strict_json(held_path)
    require(held.get('commandId') == command and held.get('gnx', [])[6:9] == list(identity),
            'follow-up sample completion changed its expected context, pass or generation')
    atomic(session / (stem + '.held.response'), sample_held_bytes(held, owner_profile=owner, record=1))
    retired_path = session / (stem + '.retired.json')
    result = results / (stem + '.memory')
    for path in (retired_path, session / (stem + '.retire'), result):
        wait_file(path, bridge, running, timeout)
        identities[path] = digest(regular(path))
    retired = strict_json(retired_path)
    response = sample_retired_bytes(retired, held, owner_profile=owner, record=1)
    require(uint(retired.get('serviceCycles'), 64) > 0 and uint(retired.get('writeBusBytes'), 64) > 0,
            'follow-up sample draw did not observe service and output writes')
    with SparseMemory(baseline) as before, SparseMemory(result) as after:
        verify_gallium_draw(before, after, description, sources, data, profile,
                            qualifier_samples=4, owner_profile=owner, identity=identity)
    check_inputs(identities)
    atomic(session / (stem + '.retired.response'), response)
    print(f'Original Mesa sample record 1 retired in {retired["serviceCycles"]} service cycles', flush=True)
    return retired


def exchange_read_cancel(session, bridge, running, timeout, identities, *, command, index, satp, read_line,
                         previous, result, verify, pair=None):
    """Drive the Linux reset request and authorize retirement only after checking physical memory."""
    stem = f'record-{index}'
    reset_stem = stem + '.reset.'
    plan = session / (reset_stem + 'plan')
    target = b'OGJCP002' + struct.pack('<Q', read_line)
    atomic(plan, target)
    identities[plan] = digest(plan)
    held_path = session / (reset_stem + 'held.json')
    wait_file(held_path, bridge, running, timeout)
    reset_held = strict_json(held_path)
    atomic(session / (reset_stem + 'held.response'),
           reset_receipt(reset_held, 'held', command, index, read_line, satp, pair=pair))
    request = session / (reset_stem + 'request')
    wait_file(request, bridge, running, timeout)
    request = regular(request)
    identities[request] = digest(request)
    ack_path = session / (reset_stem + 'ack.json')
    wait_file(ack_path, bridge, running, timeout)
    ack = strict_json(ack_path)
    reply = reset_receipt(ack, 'ack', command, index, read_line, satp, reset_held, pair=pair)
    wait_file(result, bridge, running, timeout)
    identities[result] = digest(result)
    with SparseMemory(previous) as before, SparseMemory(result) as after:
        verify(before, after)
    check_inputs(identities)
    atomic(session / (reset_stem + 'ack.response'), reply)
    irq = session / (reset_stem + 'irq')
    wait_file(irq, bridge, running, timeout)
    irq = regular(irq)
    identities[irq] = digest(irq)
    retired_path = session / (reset_stem + 'retired.json')
    wait_file(retired_path, bridge, running, timeout)
    retired = strict_json(retired_path)
    atomic(session / (reset_stem + 'retired.response'),
           reset_receipt(retired, 'retired', command, index, read_line, satp, ack, pair=pair))


def exchange(directory, start, bridge, discovery, identities, timeout, recovery=False, *, mesa=False,
             uniform_recovery=False, uniform_stage='gs', vertex_mutation=False, patch_recipe=None, paired=False,
             instance_divisor=False, pixel_mask=False, abi10_profile=False, bounded_draw=False, short_uniforms=False, ordinary_domain=None,
             companion_read_stage=None, companion_read_fault=False, attribute_capacity=False, uniform_rebind=False,
             patch_endpoints=False, cross_context=False, hold_companion_read=False, tessellation_mode=None,
             paired_recovery=False, hold_patch_reply=None, patch_reply_recovery=None, patch_compute_first=False,
             ordinary_index_bytes=1, ordinary_two_patches=False, instanced_patches=False, full_input_patch=False,
             checked_textures=False, buffer_textures=False, gather_textures=False, layered_textures=False,
             multisample_textures=False, border_textures=False, sampler_arrays=False, shadow_gather_textures=False,
             compressed_textures=False, compressed_read_fault=False, compressed_recovery=False, compressed_format_set=None,
             indexed_blend=False, advanced_blend=None, advanced_srgb=False, advanced_barrier=False,
             projective_textures=False, volume_textures=False,
             projective_shadow_textures=False, wide_raster_shape=None, polygon_offset=False, texture_extents=False, varying_capacity=False,
             sample_followup_profile=None, joint_sample_inputs=False, joint_dither=None, attachmentless_sample_mode=None,
             joint_alpha_to_coverage=False,
             ordinary_gs_draw=False, stage_precision=False, precision_recovery=False,
             volume_recovery=False, cancel_held_read=False):
    session, results = directory / 'session', directory / 'results'
    memory, layout = session / 'union.memory', session / 'original-inputs.json'
    first = session / 'record-0.capture'
    read_recovery = compressed_recovery or precision_recovery or volume_recovery
    wait_file(directory / 'build/producer-build.json', bridge, None, timeout)
    for path in (layout, memory, first):
        wait_file(path, bridge, None, timeout)
    check_producer_build(directory, identities, mesa=mesa, vertex_mutation=vertex_mutation,
                         patch_endpoints=patch_endpoints)
    with SparseMemory(memory) as initial:
        inputs = strict_json(layout)
        if mesa:
            context, rows = mesa_records(inputs, initial, uniform_recovery=uniform_recovery,
                                         vertex_mutation=vertex_mutation, patch_recipe=patch_recipe,
                                         instance_divisor=instance_divisor, pixel_mask=pixel_mask,
                                         ordinary_domain=ordinary_domain, attribute_capacity=attribute_capacity,
                                         uniform_rebind=uniform_rebind, patch_endpoints=patch_endpoints,
                                         cross_context=cross_context, tessellation_mode=tessellation_mode,
                                         paired_recovery=paired_recovery, compressed_recovery=compressed_recovery,
                                         precision_recovery=precision_recovery, volume_recovery=volume_recovery,
                                         cancel_held_read=cancel_held_read,
                                         indexed_blend=indexed_blend,
                                         advanced_blend=advanced_blend, advanced_srgb=advanced_srgb,
                                         advanced_barrier=advanced_barrier, polygon_offset=polygon_offset,
                                         joint_sample_inputs=joint_sample_inputs, joint_dither=joint_dither,
                                         joint_alpha_to_coverage=joint_alpha_to_coverage,
                                         attachmentless_sample_mode=attachmentless_sample_mode)
        else:
            context, rows = original_records(inputs, initial, recovery=recovery)
    if sample_followup_profile is not None:
        require(len(rows) == 1, 'sample follow-up requires one original joint draw')
    identities.update({path: digest(path) for path in (layout, memory, first)})
    running = start(memory, results, session)

    def finish_companion(stem, pair, geometry_hold_cycles=0):
        companion = session / (stem + '.companion.held.json')
        wait_file(companion, bridge, running, timeout)
        held_companion = strict_json(regular(companion))
        response = pair.held_response(held_companion, geometry_hold_cycles=geometry_hold_cycles)
        identities[companion] = digest(companion)
        check_inputs(identities)
        atomic(session / (stem + '.companion.held.response'), response)
        companion_retired = session / (stem + '.companion.retired.json')
        wait_file(companion_retired, bridge, running, timeout)
        pair.check_retired(strict_json(regular(companion_retired)))
        trace = regular(session / (stem + '.companion.retire'))
        identities.update({path: digest(path) for path in (companion_retired, trace)})
        outcome = 'retired with one physical read fault' if pair.companion_fault else 'retired'
        if pair.geometry_first:
            timing = f'after geometry retired during {geometry_hold_cycles} held compute read cycles'
        elif pair.patch_reply:
            timing = (f'while the {pair.patch_reply} patch response was still held '
                      f'after {held_companion["heldPatchCycles"]} cycles')
        else:
            timing = (f'after {held_companion[f"held{pair.hold_channel.capitalize()}Cycles"]} '
                      f'held geometry {pair.hold_channel} cycles')
        print(f'Original Mesa geometry record {pair.record}: compute {pair.command} {outcome} {timing}', flush=True)

    commands, retired_records = set(), []
    context_mappings = {}
    base_programs = None
    previous = memory
    original_satp = None
    original_texture_line = None
    try:
        with ExitStack() as snapshots:
            initial = snapshots.enter_context(SparseMemory(memory))
            for index, row in enumerate(rows):
                stem = f'record-{index}'
                packet = session / (stem + '.capture')
                if index:
                    wait_file(packet, bridge, running, timeout)
                    identities[packet] = digest(packet)
                if (advanced_barrier or read_recovery) and index:
                    baseline = results / (stem + '.before.memory')
                    uploads = session / (stem + '.append.memory')
                    mappings = session / (stem + '.append.ptes')
                    for path in (baseline, uploads, mappings):
                        wait_file(path, bridge, running, timeout)
                        identities[path] = digest(path)
                    initial = snapshots.enter_context(SparseMemory(baseline))
                    with SparseMemory(previous) as old, SparseMemory(uploads) as new:
                        if advanced_barrier:
                            verify_blend_continuation(old, new, initial, mappings.read_bytes(), row)
                        else:
                            verify_geometry_continuation(old, new, initial, mappings.read_bytes(), original_satp)
                    previous = baseline
                data = packet.read_bytes()
                row_context = row.get('context', context)
                patch_reply = hold_patch_reply
                patch_recovery = None
                if paired_recovery:
                    _, mode, read_stage, uniform = PAIRED_RECOVERY_CASES[index % len(PAIRED_RECOVERY_CASES)]
                elif volume_recovery and index == 0:
                    mode, read_stage, uniform = FRAGMENT_READ_FAULT, 'fs', 'volume'
                elif precision_recovery and index == 0:
                    mode, read_stage, uniform = FRAGMENT_READ_FAULT, 'fs', 'precision'
                elif compressed_read_fault or (compressed_recovery and index == 0):
                    mode, read_stage, uniform = FRAGMENT_READ_FAULT, 'fs', 'compressed'
                else:
                    mode, uniform = (mesa_case(index, uniform_recovery, cross_context)
                                     if mesa else (record_mode(index, recovery), None))
                    read_stage = 'tes' if cross_context else uniform_stage
                    if mode == 'read-fault':
                        mode = MESA_READ_FAULT_MODES.get(uniform_stage, mode)
                if cancel_held_read and index == 0:
                    require(read_recovery and mode == FRAGMENT_READ_FAULT, 'no selected fragment read to cancel')
                    mode = 'cancel'
                if patch_reply_recovery:
                    if row['patchEndpoint'] == 'low':
                        patch_recovery = patch_reply_recovery
                        mode = patch_failure_mode(hold_patch_reply, patch_recovery)
                    else:
                        patch_reply = None
                pair = None
                if paired:
                    geometry, pair = paired_capture(data, discovery, row_context, row, initial, mode=mode)
                    command, regs, writable, fault = geometry
                else:
                    command, regs, writable, fault = capture(data, discovery, row_context, row, mode=mode)
                if read_recovery:
                    if index:
                        require(regs[0x14c] == original_satp, 'read recovery changed its Sv32 root or ASID')
                    else:
                        original_satp = regs[0x14c]
                if sample_followup_profile is not None:
                    original_satp = regs[0x14c]
                    require(regs[0x150] == original_satp, 'joint draw used different vector and instruction roots')
                tags = {command, pair.command} if pair else {command}
                require(not tags & commands, 'geometry or compute command identity was reused')
                owned_writable((row,) if advanced_barrier else rows, row, writable)
                commands.update(tags)
                if mesa:
                    if checked_textures:
                        row['checkedTextures'] = True
                        row['bufferTextures'] = buffer_textures
                        row['gatherTextures'] = gather_textures
                        if projective_textures:
                            row['projectiveTextures'] = True
                        if volume_textures:
                            row['volumeTextures'] = True
                        if projective_shadow_textures:
                            row['projectiveShadowTextures'] = True
                        row['compressedTextures'] = compressed_textures
                        if compressed_format_set is not None:
                            row['compressedFormatSet'] = compressed_format_set
                        row['shadowGatherTextures'] = shadow_gather_textures
                        row['layeredTextures'] = layered_textures
                        if texture_extents:
                            row['textureExtents'] = texture_extents
                        row['multisampleTextures'] = multisample_textures
                        row['borderTextures'] = border_textures
                        row['samplerArrays'] = sampler_arrays
                    if instanced_patches:
                        row['instancedPatches'] = True
                    if varying_capacity:
                        row['varyingCapacity'] = True
                    if ordinary_two_patches:
                        row['ordinaryTwoPatches'] = True
                    if full_input_patch:
                        row['fullInputPatch'] = True
                    if ordinary_gs_draw:
                        row['ordinaryGsDraw'] = True
                    if wide_raster_shape:
                        row['wideRasterShape'] = wide_raster_shape
                    if ordinary_index_bytes != 1:
                        row['indexBytes'] = ordinary_index_bytes
                    if (advanced_barrier or read_recovery) and index:
                        # Both ordinary draws use the same linked programs.
                        # Check their original bytes in each protected graph.
                        code = base_programs
                    else:
                        code = []
                        for stage in range(5):
                            path = regular(session / f'{stem}-stage-{stage}.words')
                            code.append(path.read_bytes())
                            identities[path] = digest(path)
                    if stage_precision:
                        verify_stage_precision_programs(code)
                        row['stagePrecision'] = True
                    if short_uniforms:
                        row['shortUniforms'] = True
                    uniform_lines, tes_read = protected_graph(initial, regs, row_context, row, code,
                                                              abi10_profile=abi10_profile, bounded_draw=bounded_draw)
                    if projective_textures or volume_textures or projective_shadow_textures:
                        verify_projective_programs(code, volume=volume_textures, shadow=projective_shadow_textures)
                    elif gather_textures:
                        verify_gather_programs(code)
                    if compressed_textures:
                        verify_compressed_programs(code)
                    if compressed_recovery or volume_recovery:
                        line = uniform_lines['fs']['volume' if volume_recovery else 'compressed']
                        if index:
                            require(line == original_texture_line, 'texture recovery replaced its faulted line')
                        else:
                            original_texture_line = line
                    if shadow_gather_textures:
                        verify_shadow_gather_programs(code, row['domain'])
                    if layered_textures:
                        verify_layered_programs(code, row['domain'])
                    if texture_extents:
                        verify_texture_extent_programs(code, row['domain'], volume=texture_extents == 'volume')
                    if multisample_textures:
                        verify_multisample_programs(code, row['domain'])
                    if border_textures:
                        verify_border_programs(code, row['domain'])
                    if sampler_arrays:
                        verify_sampler_array_programs(code)
                    if cross_context:
                        observe_context_mapping(context_mappings, row_context, regs, tes_read,
                                                uniform_lines['tes']['default'])
                    if (advanced_barrier or read_recovery) and not index:
                        base_programs = code
                    elif patch_endpoints:
                        variant = row['patchEndpoint']
                        if variant == 'high':
                            base_programs = code
                        else:
                            verify_patch_variant_code(base_programs, code, variant)
                    elif vertex_mutation or uniform_rebind:
                        if index % 2 == 0:
                            base_programs = code
                        elif vertex_mutation:
                            require(code[0] != base_programs[0] and code[1:] == base_programs[1:],
                                    'original vertex mutation did not change only the VS executable')
                        else:
                            require(code == base_programs, 'uniform rebinding changed protected shader code')
                if fault:
                    image = row['allocation'] + row['imageOffset'] + WRITE_FAULT_OFFSET
                    require(fault[0] == image and
                            physical(initial, regs[0x14c], fault[1], 64, 7) == fault[0],
                            'geometry write fault physical/VA mapping is not the row image line')
                read_line = 0
                if mode in (*READ_FAULT_MODES, 'cancel'):
                    read_line = uniform_lines[read_stage][uniform] if mesa else geometry_read_line(initial, regs, row)
                result = results / (stem + '.memory')
                if pair:
                    if hold_companion_read and (patch_reply or not patch_compute_first):
                        pair = pair.with_companion_hold(writable, companion_fault=companion_read_fault,
                                                        patch_reply=patch_reply, patch_recovery=patch_recovery,
                                                        patch_compute_first=patch_compute_first)
                    elif companion_read_stage:
                        pair = pair.with_read_hold(uniform_lines[companion_read_stage]['default'], writable,
                                                   companion_fault=companion_read_fault)
                    plan = session / (stem + '.pair.plan')
                    atomic(plan, pair.plan())
                    identities[plan] = digest(plan)
                    if not pair.geometry_first:
                        finish_companion(stem, pair)
                if mode == 'cancel':
                    def verify_cancel(before, after):
                        verify = verify_mesa_images if mesa else verify_guards
                        verify(before, after, rows, row, writable, mode=mode)

                    exchange_read_cancel(session, bridge, running, timeout, identities, command=command, index=index,
                                         satp=regs[0x14c], read_line=read_line, previous=previous,
                                         result=result, verify=verify_cancel, pair=pair)
                    previous = result
                else:
                    read_fault_line = read_line if mode in READ_FAULT_MODES else 0
                    if read_fault_line:
                        plan = session / (stem + '.uniform-fault.plan')
                        target = b'OGJFP001' + struct.pack('<Q', read_line)
                        atomic(plan, target)
                        identities[plan] = digest(plan)
                    held_path = session / (stem + '.held.json')
                    wait_file(held_path, bridge, running, timeout)
                    held_receipt = strict_json(held_path)
                    geometry_first = bool(pair and pair.geometry_first)
                    held_cycles = pair.check_companion_hold(held_receipt) if geometry_first else 0
                    held = receipt_words(held_receipt, 'held', command, row_context, row,
                                         mode=mode, read_fault_line=read_fault_line)
                    check_inputs(identities)
                    atomic(session / (stem + '.held.response'), b'OGJH0001' + held)
                    retired_path = session / (stem + '.retired.json')
                    wait_file(retired_path, bridge, running, timeout)
                    retired = strict_json(retired_path)
                    response = retired_receipt(retired, held, command, row_context, row, mode=mode,
                                               read_fault_line=read_fault_line, companion_pending=geometry_first)
                    if geometry_first:
                        held_cycles = pair.check_companion_hold(retired, since=held_cycles)
                    trace = regular(session / (stem + '.retire'))
                    identities[trace] = digest(trace)
                    wait_file(result, bridge, running, timeout)
                    identities[result] = digest(result)
                    with SparseMemory(previous) as before, SparseMemory(result) as after:
                        if mesa:
                            verify_mesa_images(before, after, rows, row, writable, mode=mode)
                        else:
                            verify_guards(before, after, rows, row, writable, mode=mode, fault=fault)
                    previous = result
                    check_inputs(identities)
                    atomic(session / (stem + '.retired.response'), response)
                    if geometry_first:
                        verified = session / (stem + '.geometry.verified')
                        wait_file(verified, bridge, running, timeout)
                        require(regular(verified).read_bytes() == b'OGJGA001' + struct.pack('<I', index),
                                'driver geometry fence acknowledgment changed record identity')
                        identities[verified] = digest(verified)
                        finish_companion(stem, pair, held_cycles)
                retired_records.append(retired)
                producer = 'Original Mesa' if mesa else 'Synthetic'
                print(f'{producer} geometry record {index} retired in {retired["serviceCycles"]} service cycles',
                      flush=True)
        count = len(rows)
        if sample_followup_profile is not None:
            identity = (context, rows[0]['pass'] + 1, rows[0]['generation'] + 1)
            sample_retired = exchange_followup_sample(
                session, results, bridge, running, sample_followup_profile,
                identities, timeout, previous, original_satp, command, identity)
            retired_records.append(sample_retired)
            count += 1
        check_inputs(identities)
        atomic(session / 'oracle-authorized.response', b'OGJBA001' + struct.pack('<I', count))
        wait_cleanup(session / 'cleanup.json', bridge, running, timeout)
        cleanup_checked(strict_json(session / 'cleanup.json'), count)
        require(running.wait(timeout=timeout) == 0, 'DUT rejected native context cleanup')
        check_inputs(identities)
        atomic(session / 'final-authorized.response', b'OGJOK001' + struct.pack('<I', count))
        require(bridge.wait(timeout=timeout) == 0, 'native producer rejected final release')
        return retired_records
    finally:
        stop_group(running)


def exchange_feedback(directory, start, bridge, identities, timeout, domain, append):
    session, results = directory / 'session', directory / 'results'
    memory, layout = session / 'union.memory', session / 'original-inputs.json'
    target = session / 'feedback-inputs.json'
    for path in (directory / 'build/producer-build.json', layout, target, memory):
        wait_file(path, bridge, None, timeout)
    check_producer_build(directory, identities, mesa=True)
    identities.update({path: digest(path) for path in (layout, target, memory)})
    running = start(memory, results, session)
    try:
        count = 2 if append else 1
        with SparseMemory(memory) as original:
            context, rows = mesa_records(strict_json(layout), original, pixel_mask=True, ordinary_domain=domain)
        for index, (begin, draw, last) in enumerate(((0, 1, 4), (5, 7, 10))[:count]):
            wait_file(session / f'feedback-{last}.response', bridge, running, timeout)
            commands = {phase: regular(session / f'feedback-{phase}.request') for phase in range(begin, last + 1)}
            code = [regular(session / f'record-0-stage-{stage}.words') for stage in range(5)]
            initial = regular(results / 'record-1.before.memory') if index else memory
            result = regular(results / f'record-{index}.memory')
            identities.update({path: digest(path) for path in (*commands.values(), *code, initial, result)})
            row = {**rows[0], 'record': index, 'generation': index + 1, 'pass': index + 1}
            with SparseMemory(initial) as before, SparseMemory(result) as after:
                verify_feedback_capture(before, after, context, row, strict_json(target),
                                        commands[begin].read_bytes(), commands[draw].read_bytes(),
                                        [path.read_bytes() for path in code], append=append, restored=bool(index))
        check_inputs(identities)
        atomic(session / 'oracle-authorized.response', b'OGJBA001' + struct.pack('<I', count))
        wait_cleanup(session / 'cleanup.json', bridge, running, timeout)
        cleanup_checked(strict_json(session / 'cleanup.json'), count)
        require(running.wait(timeout=timeout) == 0, 'DUT rejected original feedback cleanup')
        check_inputs(identities)
        atomic(session / 'final-authorized.response', b'OGJOK001' + struct.pack('<I', count))
        require(bridge.wait(timeout=timeout) == 0, 'feedback producer rejected final release')
    finally:
        stop_group(running)


def run(build, dut, timeout, recovery=False, *, mesa=False, resource_bounds=False, bounded_draw=False, short_uniforms=False, uniform_recovery=False, uniform_stage='gs',
        vertex_mutation=False, patch_recipe=None, paired=False, instance_divisor=False, pixel_mask=False,
        gjp3_profile=False, gjp4_profile=False, ordinary_domain=None, feedback_capture=False, feedback_append=False,
        full_capacity=False, companion_read_stage=None, companion_read_fault=False, attribute_capacity=False,
        uniform_rebind=False, patch_endpoints=False, cross_context=False, hold_companion_read=False,
        tessellation_mode=None, paired_recovery=False, hold_patch_reply=None, patch_reply_recovery=None,
        patch_compute_first=False, ordinary_index_bytes=1, ordinary_two_patches=False, instanced_patches=False,
        full_input_patch=False, checked_textures=False, buffer_textures=False, gather_textures=False,
        layered_textures=False, multisample_textures=False, border_textures=False, sampler_arrays=False,
        shadow_gather_textures=False, compressed_textures=False, compressed_read_fault=False,
        compressed_recovery=False, compressed_format_set=None,
        indexed_blend=False, advanced_blend=None, advanced_srgb=False, advanced_barrier=False,
        verilator=False, producer_memory_mib=None, projective_textures=False, volume_textures=False,
        projective_shadow_textures=False, wide_raster_shape=None, polygon_offset=False,
        texture_extents=False, varying_capacity=False, joint_then_sample=False, joint_sample_inputs=False, joint_dither=None,
        joint_alpha_to_coverage=False,
        attachmentless_sample_mode=None, ordinary_gs_draw=False, stage_precision=False, precision_recovery=False,
        volume_recovery=False, cancel_held_read=False):
    sampler_arrays = sampler_arrays or varying_capacity
    require(not projective_textures or (gather_textures and ordinary_domain is not None and verilator),
            'projective textures require the shared ordinary 4x4 texture fixture and a Verilator executor')
    checked_textures = (checked_textures or buffer_textures or gather_textures or layered_textures or
                        multisample_textures or border_textures or sampler_arrays or shadow_gather_textures or
                        compressed_textures or volume_textures or projective_shadow_textures or texture_extents)
    gjp5 = checked_textures or indexed_blend or advanced_blend is not None or attachmentless_sample_mode is not None
    require(not advanced_barrier or advanced_blend, 'framebuffer blend barrier requires original advanced draws')
    require(not joint_then_sample or (verilator and advanced_blend and ordinary_domain is not None and not advanced_barrier),
            'sample follow-up requires one original advanced blend draw on the shared Verilator model')
    require(not verilator or gjp5 or ordinary_gs_draw, 'the Verilator executor requires a GJP5 replay')
    require(not wide_raster_shape or (wide_raster_shape in ('point', 'line') and verilator and
                                     gather_textures and ordinary_domain is not None),
            'the wide raster fixture requires an ordinary Gallium gather draw on GJP5 Verilator')
    require(not polygon_offset or (verilator and gather_textures and ordinary_domain == 1 and
                                   not (wide_raster_shape or tessellation_mode or ordinary_two_patches)),
            'polygon offset requires an ordinary Gallium triangle gather draw on GJP5 Verilator')
    require(not gjp3_profile or mesa, 'GJP3 profile selection requires an original Mesa recipe')
    require(ordinary_index_bytes == 1 or (ordinary_index_bytes in (0, 2, 4) and ordinary_domain is not None and
            patch_recipe in PATCH_LAYOUTS and gjp4_profile and not feedback_capture),
            'array draws and wide indices require an ordinary GJP4 patch draw')
    require(not gjp4_profile or (not gjp3_profile and mesa),
            'GJP4 profile selection requires an original Mesa recipe')
    require(not full_input_patch or (ordinary_domain is not None and patch_endpoints and gjp4_profile and
            not (attribute_capacity or ordinary_two_patches or tessellation_mode or feedback_capture)),
            'the full VS input patch fixture requires an ordinary single-patch GJP4 layout')
    original_draw = mesa and not (recovery or uniform_recovery or vertex_mutation)
    require(not varying_capacity or (original_draw and attribute_capacity and pixel_mask and ordinary_domain == 1
            and not (gjp3_profile or gjp4_profile or indexed_blend or advanced_blend or
                     paired or patch_recipe or ordinary_two_patches or instanced_patches)),
            'varying capacity requires the original GJP5 triangle with the full vertex attribute interface')
    ordinary_textures = (sampler_arrays or buffer_textures or multisample_textures or
                         layered_textures or gather_textures or border_textures or shadow_gather_textures or
                         compressed_textures or volume_textures or projective_shadow_textures or texture_extents)
    read_recovery = compressed_recovery or precision_recovery or volume_recovery
    require(not cancel_held_read or (verilator and read_recovery),
            'held read cancellation requires a Verilator read recovery recipe')
    require(not volume_recovery or (volume_textures == 'offset' and
            not (stage_precision or compressed_textures or compressed_read_fault or compressed_recovery)),
            'volume read recovery requires the projected 3D offset draw')
    require(not precision_recovery or (stage_precision and not (compressed_recovery or compressed_read_fault)),
            'precision read recovery requires the five-stage precision draw')
    require(not stage_precision or (ordinary_domain is not None and buffer_textures),
            'five-stage precision requires the ordinary buffer texture draw')
    require(not texture_extents or (ordinary_domain is not None and verilator),
            'texture extents require an ordinary Gallium draw and a prepared Verilator executor')
    require(texture_extents != 'volume' or ordinary_domain == 1, 'the volume extent uses the triangle draw')
    require(not (volume_textures or projective_shadow_textures) or (ordinary_domain is not None and verilator),
            'projective volume and shadow textures require an ordinary Gallium draw and a Verilator executor')
    require(not shadow_gather_textures or ordinary_domain is not None,
            'shadow gather requires the ordinary Gallium draw fixture')
    require(not compressed_textures or (ordinary_domain is not None and verilator),
            'compressed textures require an ordinary Gallium draw and a prepared Verilator executor')
    require(not (compressed_read_fault or compressed_recovery) or compressed_textures,
            'the compressed read fault requires the original compressed texture draw')
    require(not (compressed_read_fault and compressed_recovery), 'select one compressed read fault recipe')
    require(compressed_format_set is None or (compressed_textures and not (compressed_read_fault or compressed_recovery)
            and type(compressed_format_set) is int and 0 <= compressed_format_set < COMPRESSED_FORMAT_SET_COUNT),
            'select an ordinary compressed format set without fault injection')
    require(not checked_textures or (original_draw and pixel_mask and
            (ordinary_domain is None or ordinary_textures) and
            (not attribute_capacity or (sampler_arrays and ordinary_domain is not None)) and
            not (gjp3_profile or gjp4_profile or paired or patch_recipe or uniform_rebind)),
            'checked textures require the original GJP5 pixel mask replay')
    require(not (indexed_blend or advanced_blend) or (original_draw and pixel_mask and ordinary_domain is not None and not
            (gjp3_profile or gjp4_profile or checked_textures or feedback_capture or paired or attribute_capacity or
             patch_recipe or uniform_rebind)), 'blend replay requires an original GJP5 draw')
    require(not paired or (original_draw and not (instance_divisor or pixel_mask)),
            'paired replay requires original single-sample Mesa draws')
    require(companion_read_stage is None or (paired and companion_read_stage in UNIFORM_TARGETS),
            'an original shader read hold requires a paired replay and a supported stage')
    require(not hold_companion_read or (paired and gjp4_profile and companion_read_stage is None),
            'holding the compute read requires a paired GJP4 replay')
    require(not companion_read_fault or companion_read_stage or hold_companion_read,
            'a companion argument read fault requires a paired read hold')
    require(not paired_recovery or (hold_companion_read and patch_endpoints and not companion_read_fault),
            'paired recovery requires original endpoints and a healthy held compute argument read')
    require(hold_patch_reply is None or (hold_patch_reply in PATCH_REPLY_SOURCES and hold_companion_read and
            patch_endpoints and not (paired_recovery or companion_read_fault)),
            'patch reply hold requires original endpoints and a healthy held compute argument read')
    require(patch_reply_recovery is None or (hold_patch_reply and patch_reply_recovery in PATCH_REPLY_RECOVERY and
            (patch_reply_recovery != 'reject-during-cancel' or hold_patch_reply == 'evaluation-read')),
            'patch reply recovery requires a held reply and late rejection requires a TES read')
    require(not patch_compute_first or hold_patch_reply, 'compute-first retirement requires a held patch response')
    require(not instance_divisor or (original_draw and not (paired or pixel_mask or patch_recipe)),
            'instance divisor replay requires the original Mesa draw recipe')
    require(not attribute_capacity or (original_draw and not (paired or instance_divisor or feedback_capture)
            and (not (pixel_mask or patch_recipe) or ordinary_domain is not None)),
            'attribute capacity replay requires the original indexed Mesa recipe')
    require(patch_recipe is None or (patch_recipe in PATCH_LAYOUTS and mesa and
            not uniform_recovery and not recovery and not vertex_mutation),
            'patch capacity requires the original Mesa recipe')
    require(not patch_endpoints or (gjp4_profile and patch_recipe and not uniform_rebind),
            'TES endpoints require an original GJP4 patch capacity recipe')
    require(not cross_context or (gjp4_profile and patch_recipe in PATCH_LAYOUTS and patch_endpoints and
            not paired and ordinary_domain is None),
            'context switching requires unpaired original GJP4 patch endpoints')
    require(not vertex_mutation or (mesa and not uniform_recovery and not recovery),
            'vertex mutation requires original Mesa draw pairs')
    require(not uniform_recovery or (mesa and not recovery), 'uniform recovery requires original Mesa draws')
    require(not uniform_rebind or (gjp4_profile and original_draw and not
            (paired or patch_recipe or instance_divisor or pixel_mask or attribute_capacity or feedback_capture)),
            'uniform rebinding requires the original GJP4 draw recipe')
    require(not pixel_mask or (original_draw and not (paired or instance_divisor) and
            (patch_recipe is None or (ordinary_domain is not None and patch_endpoints and not feedback_capture))),
            'GS pixel-mask replay requires the original four-sample Mesa recipe')
    require(ordinary_domain is None or (pixel_mask and ordinary_domain in range(RECORDS)),
            'ordinary Gallium draw requires a four-sample Mesa domain')
    require(tessellation_mode is None or (tessellation_mode in TESSELLATION_SPACING and
            ordinary_domain is not None and patch_endpoints), 'tessellation mode requires an ordinary patch draw')
    require(not feedback_append or feedback_capture, 'feedback append requires feedback capture')
    require(not feedback_capture or (gjp4_profile and ordinary_domain is not None),
            'feedback capture requires one original GJP4 domain')
    require(uniform_stage in UNIFORM_TARGETS and (uniform_recovery or uniform_stage == 'gs'),
            'unsupported original uniform recovery stage')
    if joint_then_sample:
        count, success = 2, 'GALLIUM_JOINT_THEN_SAMPLE_DUT_CLEANUP records=2'
    elif paired_recovery:
        count, success = PAIRED_RECOVERY_RECORDS, MESA_PAIRED_RECOVERY_SUCCESS
    elif cross_context:
        count, success = CONTEXT_SWITCH_RECORDS, MESA_CONTEXT_SWITCH_SUCCESS
    elif uniform_recovery:
        count, success = UNIFORM_RECOVERY_RECORDS, MESA_RECOVERY_SUCCESS
    elif uniform_rebind:
        count, success = UNIFORM_REBIND_RECORDS, MESA_REBIND_SUCCESS
    elif vertex_mutation:
        count, success = VERTEX_MUTATION_RECORDS, MESA_MUTATION_SUCCESS
    elif patch_endpoints and ordinary_domain is None:
        count, success = PATCH_ENDPOINT_RECORDS, MESA_PATCH_ENDPOINT_SUCCESS
    elif patch_recipe and ordinary_domain is None:
        count, success = RECORDS, MESA_PATCH_SUCCESS[patch_recipe]
    elif paired:
        count, success = RECORDS, MESA_PAIR_SUCCESS
    elif instance_divisor:
        count, success = RECORDS, MESA_INSTANCE_SUCCESS
    elif ordinary_domain is not None:
        count = 2 if feedback_append or advanced_barrier or read_recovery else 1
        success = (f'ORIGINAL_MESA_JOINT_FEEDBACK_DUT_CLEANUP records={count}' if feedback_capture else
                   f'ORDINARY_GALLIUM_JOINT_DRAW_DUT_CLEANUP records={count}')
    elif attribute_capacity:
        count, success = RECORDS, MESA_ATTRIBUTE_SUCCESS
    elif buffer_textures:
        count, success = RECORDS, MESA_BUFFER_TEXTURE_SUCCESS
    elif layered_textures:
        count, success = RECORDS, MESA_LAYERED_TEXTURE_SUCCESS
    elif multisample_textures:
        count, success = RECORDS, MESA_MULTISAMPLE_TEXTURE_SUCCESS
    elif border_textures:
        count, success = RECORDS, MESA_BORDER_TEXTURE_SUCCESS
    elif sampler_arrays:
        count, success = RECORDS, MESA_SAMPLER_ARRAY_SUCCESS
    elif checked_textures:
        count, success = RECORDS, MESA_TEXTURE_SUCCESS
    elif pixel_mask:
        count, success = RECORDS, MESA_MASK_SUCCESS
    elif mesa:
        count, success = RECORDS, MESA_PRODUCER_SUCCESS
    elif recovery:
        count, success = RECOVERY_RECORDS, PRODUCER_RECOVERY_SUCCESS
    else:
        count, success = RECORDS, PRODUCER_SUCCESS
    mesa_root = None
    if mesa:
        git_common = subprocess.check_output(['git', 'rev-parse', '--path-format=absolute', '--git-common-dir'],
                                             cwd=ROOT, text=True).strip()
        mesa_root = Path(git_common).parent
    artifact = ROOT / '.artifacts'
    artifact.mkdir(exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix='joint-geometry-live-', dir=artifact))
    name = 'opengpu-joint-geometry-' + uuid.uuid4().hex
    bridge = probe = running = None
    keep = False

    def terminate(_number, _stack):
        raise KeyboardInterrupt('synthetic geometry qualification interrupted')

    previous_sigterm = signal.signal(signal.SIGTERM, terminate)
    try:
        lock_name = VERILATOR_LOCK if verilator else '.native-flashsim-build.lock'
        with regular(build / lock_name).open('rb') as lock:
            fcntl.flock(lock, fcntl.LOCK_SH | fcntl.LOCK_NB)
            model_advanced_blend = advanced_blend is not None
            model_sample_transport = False
            use_gss7 = resource_bounds or joint_dither is not None or indexed_blend == 'signed'
            if verilator:
                executable, identities, model_advanced_blend, model_sample_transport = verilator_qualification(
                    build, dut, require_advanced_blend=model_advanced_blend, ordered_dither=use_gss7,
                    fragment_buffers=resource_bounds, resource_bounds=resource_bounds)
            else:
                executable, identities = driver_qualification(build, dut)
            require(not joint_then_sample or model_sample_transport,
                    'sample follow-up requires checked joint geometry and GSS6 discovery on one model')
            sample_followup_profile = strict_json(regular(build / 'sample-profile.json')) if joint_then_sample else None
            identities.update({path: digest(path) for path in producer_sources()})
            identities.update({ROOT / name: digest(ROOT / name) for name in
                               ('scripts/qualify_native_joint_geometry_live.py',
                                'scripts/native_joint_geometry_live_oracle.py')})
            if mesa:
                oracle = ROOT / 'scripts/native_joint_geometry_mesa_oracle.py'
                identities[oracle] = digest(oracle)
            env = dict(os.environ, OPENGPU_NATIVE_HOST_TIMEOUT=str(timeout))
            profile = directory / 'profile.json'
            with (directory / 'probe.log').open('xb') as log:
                probe = subprocess.Popen([executable, '--probe-joint-geometry-profile', profile], env=env,
                                         stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
                require(probe.wait(timeout=timeout) == 0, 'protected geometry DUT discovery failed')
            discovery = profile_words(strict_json(regular(profile)), pixel_mask=pixel_mask or gjp3_profile,
                                      feedback=gjp4_profile, full_capacity=full_capacity,
                                      checked_textures=gjp5 or ordinary_gs_draw,
                                      advanced_blend=model_advanced_blend, sample_transport=model_sample_transport,
                                      joint_sample_inputs=True if joint_sample_inputs else None,
                                      ordered_dither=use_gss7,
                    fragment_buffers=resource_bounds, resource_bounds=resource_bounds)
            compressed_view = compressed_textures or (texture_extents and ordinary_domain != 1)
            formats = observe_graphics_capabilities(build, directory, identities) if compressed_view else b''
            atomic(directory / 'profile.bin', discovery.packet() + formats)
            (directory / 'session').mkdir()
            identities.update({path: digest(path) for path in (profile, directory / 'profile.bin')})
            with (directory / 'producer.log').open('xb') as log, \
                    (directory / 'executor.log').open('xb') as run_log:
                command = docker_command(directory, name, timeout, recovery, mesa_root=mesa_root, bounded_draw=bounded_draw, short_uniforms=short_uniforms,
                    uniform_recovery=uniform_recovery, uniform_stage=uniform_stage,
                    vertex_mutation=vertex_mutation, patch_recipe=patch_recipe, paired=paired,
                    instance_divisor=instance_divisor, pixel_mask=pixel_mask, gjp3_profile=gjp3_profile,
                    gjp4_profile=gjp4_profile, ordinary_domain=ordinary_domain, feedback_capture=feedback_capture,
                    feedback_append=feedback_append, attribute_capacity=attribute_capacity, uniform_rebind=uniform_rebind,
                    patch_endpoints=patch_endpoints, cross_context=cross_context,
                    hold_companion_read=hold_companion_read and not patch_compute_first,
                    tessellation_mode=tessellation_mode, paired_recovery=paired_recovery,
                    patch_failure=patch_failure_mode(hold_patch_reply, patch_reply_recovery) if patch_reply_recovery else None,
                    ordinary_index_bytes=ordinary_index_bytes, ordinary_two_patches=ordinary_two_patches,
                    instanced_patches=instanced_patches, full_input_patch=full_input_patch,
                    checked_textures=checked_textures, buffer_textures=buffer_textures, gather_textures=gather_textures,
                    layered_textures=layered_textures, multisample_textures=multisample_textures,
                    shadow_gather_textures=shadow_gather_textures,
                    compressed_textures=compressed_textures, compressed_read_fault=compressed_read_fault,
                    compressed_recovery=compressed_recovery, compressed_format_set=compressed_format_set,
                    border_textures=border_textures, sampler_arrays=sampler_arrays, indexed_blend=indexed_blend,
                    advanced_blend=advanced_blend, advanced_srgb=advanced_srgb, advanced_barrier=advanced_barrier,
                    producer_memory_mib=producer_memory_mib, projective_textures=projective_textures,
                    volume_textures=volume_textures, projective_shadow_textures=projective_shadow_textures,
                    wide_raster_shape=wide_raster_shape,
                    polygon_offset=polygon_offset, texture_extents=texture_extents, varying_capacity=varying_capacity,
                    joint_then_sample=joint_then_sample, joint_sample_inputs=joint_sample_inputs, joint_dither=joint_dither,
                    joint_alpha_to_coverage=joint_alpha_to_coverage,
                    attachmentless_sample_mode=attachmentless_sample_mode, ordinary_gs_draw=ordinary_gs_draw,
                    stage_precision=stage_precision, precision_recovery=precision_recovery,
                    volume_recovery=volume_recovery, cancel_held_read=cancel_held_read)
                bridge = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT, start_new_session=True)

                def start(memory, results, session):
                    nonlocal running
                    feedback_mode = '--active-joint-feedback-append' if feedback_append else '--active-joint-feedback'
                    geometry_mode = '--active-joint-geometry-owner-series'
                    if joint_then_sample:
                        geometry_mode = '--active-joint-then-sample'
                    elif advanced_barrier or read_recovery:
                        geometry_mode = '--active-joint-geometry-continuation'
                    args = ([executable, feedback_mode, memory, results, session] if feedback_capture else
                            [executable, geometry_mode, memory, results, session, str(count)])
                    running = subprocess.Popen(args, stdout=run_log,
                         stderr=subprocess.STDOUT, env=env,
                        start_new_session=True)
                    return running

                if feedback_capture:
                    exchange_feedback(directory, start, bridge, identities, timeout, ordinary_domain, feedback_append)
                    records = []
                else:
                    records = exchange(directory, start, bridge, discovery.discovery, identities, timeout, recovery,
                                       mesa=mesa, uniform_recovery=uniform_recovery, uniform_stage=uniform_stage,
                                       vertex_mutation=vertex_mutation, patch_recipe=patch_recipe, paired=paired,
                                       instance_divisor=instance_divisor, pixel_mask=pixel_mask,
                                       abi10_profile=gjp3_profile or gjp4_profile, bounded_draw=bounded_draw, short_uniforms=short_uniforms,
                                       ordinary_domain=ordinary_domain,
                                       companion_read_stage=companion_read_stage,
                                       companion_read_fault=companion_read_fault, attribute_capacity=attribute_capacity,
                                       uniform_rebind=uniform_rebind, patch_endpoints=patch_endpoints,
                                       cross_context=cross_context, hold_companion_read=hold_companion_read,
                                       tessellation_mode=tessellation_mode, paired_recovery=paired_recovery,
                                       hold_patch_reply=hold_patch_reply, patch_reply_recovery=patch_reply_recovery,
                                       patch_compute_first=patch_compute_first, ordinary_index_bytes=ordinary_index_bytes,
                                       ordinary_two_patches=ordinary_two_patches, instanced_patches=instanced_patches,
                                       full_input_patch=full_input_patch, checked_textures=checked_textures,
                                       buffer_textures=buffer_textures, gather_textures=gather_textures,
                                       layered_textures=layered_textures, multisample_textures=multisample_textures,
                                       shadow_gather_textures=shadow_gather_textures,
                                       wide_raster_shape=wide_raster_shape, polygon_offset=polygon_offset,
                                       compressed_textures=compressed_textures,
                                       compressed_read_fault=compressed_read_fault,
                                       compressed_recovery=compressed_recovery,
                                       compressed_format_set=compressed_format_set,
                                       border_textures=border_textures, sampler_arrays=sampler_arrays,
                                       indexed_blend=indexed_blend, advanced_blend=advanced_blend,
                                       advanced_srgb=advanced_srgb, advanced_barrier=advanced_barrier,
                                       projective_textures=projective_textures, volume_textures=volume_textures,
                                       projective_shadow_textures=projective_shadow_textures,
                                       texture_extents=texture_extents, varying_capacity=varying_capacity,
                                       sample_followup_profile=sample_followup_profile,
                                       ordinary_gs_draw=ordinary_gs_draw, stage_precision=stage_precision,
                                       precision_recovery=precision_recovery, volume_recovery=volume_recovery,
                                       cancel_held_read=cancel_held_read,
                                       joint_sample_inputs=joint_sample_inputs, joint_dither=joint_dither,
                                       joint_alpha_to_coverage=joint_alpha_to_coverage,
                                       attachmentless_sample_mode=attachmentless_sample_mode)
            lines = (directory / 'producer.log').read_text().splitlines()
            require(lines.count(success) == 1, 'geometry producer did not confirm acknowledged DUT cleanup')
            print(f'Verified device profile GJP{discovery.geometry_version} and acknowledged producer cleanup.')
            return records
    except BaseException as error:
        keep = True
        if bridge is not None and bridge.poll() is None:
            try:
                atomic(directory / 'error', b'geometry qualification failed; no release authorization\n')
            except (OSError, ValueError):
                pass
        for path in (directory / 'probe.log', directory / 'producer.log', directory / 'executor.log'):
            if path.is_file():
                print(''.join(path.read_text(errors='replace').splitlines(keepends=True)[-15:]),
                      file=sys.stderr, end='')
        raise
    finally:
        try:
            try:
                if running is not None and running.poll() is None:
                    stop_group(running)
            finally:
                try:
                    stop_group(probe)
                finally:
                    try:
                        stop_group(bridge)
                    finally:
                        if bridge is not None:
                            remove_container(name)
        except CleanupIncomplete:
            keep = True
            raise
        finally:
            signal.signal(signal.SIGTERM, previous_sigterm)
            if keep:
                print(f'Retained geometry inputs at {directory}', file=sys.stderr)
            else:
                shutil.rmtree(directory)


def main():
    parser = argparse.ArgumentParser(description='Qualify private-host geometry records.')
    parser.add_argument('--executor-build', type=Path, required=True)
    parser.add_argument('--dut-dir', type=Path, required=True)
    parser.add_argument('--timeout', type=int, default=900)
    parser.add_argument('--producer-memory-mib', type=int,
                        help='producer container memory limit (default 6144 for Mesa and 768 for synthetic)')
    parser.add_argument('--cancel-held-read', action='store_true',
                        help='hold the first fragment read until reset in a two-draw Verilator recovery case')
    compressed_faults = parser.add_mutually_exclusive_group()
    compressed_faults.add_argument('--compressed-read-fault', action='store_true',
                                   help='fault the original fragment sampler compressed-data read and verify DRM retirement')
    compressed_faults.add_argument('--compressed-read-fault-recovery', action='store_true',
                                   help='reuse the compressed source on the same DUT with fresh output attachments')
    compressed_faults.add_argument('--compressed-format-set', type=int, choices=range(COMPRESSED_FORMAT_SET_COUNT),
                                   help='select four formats from the original compressed mip matrix')
    raster = parser.add_mutually_exclusive_group()
    raster.add_argument('--wide-raster-point', dest='wide_raster_shape', action='store_const', const='point',
                        help='verify a three-pixel point, scissor, facing state and a seven-pixel line width in the draw')
    raster.add_argument('--wide-raster-line', dest='wide_raster_shape', action='store_const', const='line',
                        help='verify a three-pixel horizontal line, scissor and facing state in the draw')
    raster.add_argument('--polygon-offset', action='store_true',
                        help='verify polygon offset, sample depth and stencil preservation on the original D24S8 GEM')
    parser.add_argument('--build-only', action='store_true')
    parser.add_argument('--verilator', action='store_true',
                        help='use a checked Verilator executor for a GJP5 replay')
    parser.add_argument('--jobs', type=int, default=2)
    parser.add_argument('--shard-opt', choices=('-O0', '-O1', '-O2', '-O3'), default='-O2')
    parser.add_argument('--link-flag', action='append', default=[])
    parser.add_argument('--shared-model', action='store_true')
    parser.add_argument('--reuse-shared-model', action='store_true',
                        help='reuse the verified model library when rebuilding only the replay driver')
    parser.add_argument('--shard-cache', type=Path,
                        help='pin another build directory and its object hashes in build-only mode')
    profile = parser.add_mutually_exclusive_group()
    profile.add_argument('--gjp3-profile', action='store_true',
                         help='run a single-sample original Mesa recipe on the exact GJP3 host')
    profile.add_argument('--gjp4-profile', action='store_true',
                         help='run an original Mesa recipe on the exact GJP4 host')
    parser.add_argument('--full-capacity', action='store_true',
                        help='require the DUT to report the full-capacity GJP4 L2 size')
    fixture = parser.add_mutually_exclusive_group()
    fixture.add_argument('--original-instance-divisor', action='store_true',
                         help='replay original Mesa geometry with five instances and a divisor of two')
    fixture.add_argument('--original-attribute-capacity', action='store_true',
                         help='replay the original Mesa VS using all 16 vertex attribute slots')
    fixture.add_argument('--original-mesa', action='store_true',
                         help='run original linked Mesa VS/TCS/TES/GS/FS with independent MRT results')
    fixture.add_argument('--original-pixel-mask', action='store_true',
                         help='prove original GS-linked ABI10 and independent raw 4x sample images on GJP3')
    fixture.add_argument('--checked-textures', action='store_true',
                         help='verify the six-stage namespace and original VS, TCS, TES, GS and FS textures on GJP5')
    fixture.add_argument('--buffer-textures', action='store_true',
                         help='verify original VS, TCS, TES, GS and FS buffer textures on GJP5')
    fixture.add_argument('--gather-textures', action='store_true',
                         help='verify original VS, TCS, TES, GS and FS gather forms on GJP5')
    fixture.add_argument('--layered-textures', action='store_true',
                         help='verify original cube-array and stencil operations across all graphics stages on GJP5')
    fixture.add_argument('--multisample-textures', action='store_true',
                         help='verify original multisample 2D and array operations across all graphics stages on GJP5')
    fixture.add_argument('--border-textures', action='store_true',
                         help='verify original float and integer border sampling across all graphics stages on GJP5')
    fixture.add_argument('--sampler-arrays', action='store_true',
                         help='verify original dynamically uniform sampler array selections across graphics stages')
    fixture.add_argument('--attachmentless-patch-samples', type=int, choices=(1, 2, 4),
                         help='replay a single-layer attachmentless Gallium triangle patch')
    fixture.add_argument('--ordinary-draw', choices=MESA_DOMAINS,
                         help='use Gallium draw_vbo and wait on its real DRM fence on GJP3')
    fixture.add_argument('--ordinary-gs-draw', choices=MESA_DOMAINS,
                         help='ordinary non-PATCHES draw with GS bound through the joint route on GJP3')
    fixture.add_argument('--ordinary-indexed-blend', choices=MESA_DOMAINS,
                         help='verify indexed blend and float, sRGB and integer MRT samples on GJP5')
    fixture.add_argument('--ordinary-signed-indexed-blend', choices=MESA_DOMAINS,
                         help='verify simultaneous float, sRGB, unsigned and signed MRT on the GSS7/GJP6 model')
    fixture.add_argument('--ordinary-advanced-blend', choices=MESA_DOMAINS,
                         help='verify original advanced blend on an advanced-enabled GJP5 host')
    parser.add_argument('--advanced-blend-equation', choices=ADVANCED_BLEND_EQUATIONS)
    parser.add_argument('--advanced-blend-srgb', action='store_true')
    parser.add_argument('--advanced-blend-barrier', action='store_true',
                        help='blend twice into the same frame across a Gallium framebuffer barrier')
    parser.add_argument('--joint-then-sample', action='store_true',
                        help='follow one original advanced draw with a 4x sample-qualified Gallium draw in the same context')
    parser.add_argument('--joint-sample-inputs', nargs='?', const='qualifiers', choices=('qualifiers', 'minimum'),
                        help='qualify GJP6 shader qualifiers or Gallium minimum sample shading during advanced blend')
    parser.add_argument('--joint-dither', choices=('off', 'on'),
                        help='use a linear RGBA8 target on GSS7 with joint sample qualifiers and multiply blending')
    parser.add_argument('--joint-alpha-to-coverage', action='store_true',
                        help='intersect fragment alpha coverage with the four-sample shader mask on a GJP6 patch')
    fixture.add_argument('--ordinary-sampler-arrays', choices=MESA_DOMAINS,
                         help='replay Gallium stage sampler arrays on the checked GJP5 draw path')
    fixture.add_argument('--ordinary-sampler-array-attributes', choices=MESA_DOMAINS,
                         help='replay all 16 vertex attributes with the Gallium stage sampler arrays on GJP5')
    fixture.add_argument('--ordinary-stage-precision-recovery', choices=MESA_DOMAINS,
                         help='fault the FS precision operand and repeat the five-stage draw on the same device')
    fixture.add_argument('--ordinary-stage-precision', choices=MESA_DOMAINS,
                         help='replay fused and separately rounded products through all five stages')
    fixture.add_argument('--ordinary-buffer-textures', choices=MESA_DOMAINS,
                         help='replay Gallium buffer sampler views on the checked GJP5 draw path')
    fixture.add_argument('--ordinary-multisample-textures', choices=MESA_DOMAINS,
                         help='replay Gallium multisample sampler views on the checked GJP5 draw path')
    fixture.add_argument('--ordinary-layered-textures', choices=MESA_DOMAINS,
                         help='replay Gallium cube-array and stencil views on the checked GJP5 draw path')
    fixture.add_argument('--ordinary-gather-textures', choices=MESA_DOMAINS,
                         help='replay Gallium 2D gather views on the checked GJP5 draw path')
    fixture.add_argument('--ordinary-projective-textures', choices=MESA_DOMAINS,
                         help='replay original Gallium projective 2D sampling on the prepared Verilator model')
    fixture.add_argument('--ordinary-projective-shadow-textures', choices=MESA_DOMAINS,
                         help='replay original Gallium projected depth comparison on the prepared Verilator model')
    fixture.add_argument('--ordinary-volume-textures', choices=MESA_DOMAINS,
                         help='replay original Gallium projective 3D mip sampling on the prepared Verilator model')
    fixture.add_argument('--ordinary-volume-offset-recovery', choices=MESA_DOMAINS,
                         help='fault the projected 3D mip line in FS and repeat the original draw')
    fixture.add_argument('--ordinary-volume-offsets', choices=MESA_DOMAINS,
                         help='replay five linked textureProjLodOffset samples with signed 3D offsets')
    fixture.add_argument('--ordinary-volume-gradients', choices=MESA_DOMAINS,
                         help='replay textureProjGradOffset with explicit 3D gradients in VS and FS')
    fixture.add_argument('--ordinary-compressed-textures', choices=MESA_DOMAINS,
                         help='replay five linked Gallium ASTC and ETC2/EAC mip views on GJP5 Verilator')
    fixture.add_argument('--ordinary-shadow-gather-textures', choices=MESA_DOMAINS,
                         help='replay Gallium depth-comparison gathers on the checked GJP5 draw path')
    fixture.add_argument('--ordinary-border-textures', choices=MESA_DOMAINS,
                         help='replay Gallium float and integer border colors on the checked GJP5 draw path')
    fixture.add_argument('--ordinary-texture-extents', choices=MESA_DOMAINS,
                         help='replay the last texels of 2048-square 2D and cube mips or a 256-layer stencil array')
    fixture.add_argument('--ordinary-volume-extent', action='store_true',
                         help='replay the last texels of a 256-cube volume and its mip tail')
    fixture.add_argument('--ordinary-attribute-capacity', choices=MESA_DOMAINS,
                         help='use all 16 vertex attribute slots in ordinary Gallium draw_vbo')
    fixture.add_argument('--ordinary-varying-capacity', action='store_true',
                         help='replay 60 linked GS/FS components, 16 vertex attributes and 16 samplers per stage on GJP5')
    fixture.add_argument('--original-feedback', choices=MESA_DOMAINS,
                         help='check actual GTF1 control, original raw GS output and cleanup on GJP4')
    fixture.add_argument('--original-feedback-append', choices=MESA_DOMAINS,
                         help='restore the original checkpoint and append a second Gallium draw on GJP4')
    fixture.add_argument('--original-paired', action='store_true',
                         help='retire an independent compute kernel during each original Mesa domain')
    fixture.add_argument('--original-vertex-mutation', action='store_true',
                         help='compare original VS and payload mutation draw pairs across all three domains')
    fixture.add_argument('--original-full-patch', dest='patch_recipe', action='store_const', const='full',
                         help='qualify the original 32-by-64 patch with dynamic TES reads in all three domains')
    fixture.add_argument('--original-mixed-patch', dest='patch_recipe', action='store_const', const='mixed',
                         help='execute the original three-domain 32-by-60 plus 120 per-patch component programs')
    parser.add_argument('--patch-endpoints', action='store_true',
                        help='compare high and low TES selectors and a TES-only mutation in all three domains')
    parser.add_argument('--ordinary-patch-layout', choices=tuple(PATCH_LAYOUTS),
                        help='use all 32 indexed inputs and a complete TES layout with an ordinary draw')
    parser.add_argument('--ordinary-index-bytes', type=int, choices=(0, 1, 2, 4), default=1,
                        help='select arrays (0) or 8-, 16- or 32-bit indices for an ordinary GJP4 patch draw')
    parser.add_argument('--ordinary-two-patches', action='store_true',
                        help='submit two distinct control-point sets in one ordinary GJP4 PATCHES draw')
    parser.add_argument('--ordinary-instanced-patches', action='store_true',
                        help='submit two patches per instance with an original divisor binding')
    parser.add_argument('--ordinary-full-input-patch', action='store_true',
                        help='qualify a 32-by-64 VS-to-TCS input patch with an ordinary draw')
    parser.add_argument('--tessellation-mode', choices=tuple(TESSELLATION_SPACING),
                        help='qualify tessellation levels, coordinates, clipping or bounds on an ordinary patch draw')
    parser.add_argument('--cross-context', action='store_true',
                        help='alternate two context roots through patch draws, a TES fault and a reset')
    parser.add_argument('--with-companion', action='store_true',
                        help='retire an independent compute kernel during each full or mixed patch draw')
    parser.add_argument('--companion-read-stage', choices=tuple(UNIFORM_TARGETS),
                        help='hold an original stage default-uniform read during paired replay')
    parser.add_argument('--hold-companion-read', action='store_true',
                        help='retire geometry while the compute argument read response is held')
    parser.add_argument('--hold-patch-reply', choices=tuple(PATCH_REPLY_SOURCES),
                        help='hold a real patch SRAM reply until the independent compute read is held')
    parser.add_argument('--patch-reply-recovery', choices=tuple(PATCH_REPLY_RECOVERY),
                        help='cancel or reject a held patch request and replay a healthy draw without resetting')
    parser.add_argument('--patch-compute-first', action='store_true',
                        help='retire compute while the selected geometry patch reply remains held')
    parser.add_argument('--companion-read-fault', action='store_true',
                        help='return one physical AXI read error to the companion argument load')
    parser.add_argument('--paired-recovery', action='store_true',
                        help='fault and cancel full-layout geometry with an unrelated held compute read')
    fixture.add_argument('--original-uniform-recovery', action='store_true',
                         help='inject and hold original default/UBO data in every domain and verify healthy reuse')
    fixture.add_argument('--original-uniform-rebind', action='store_true',
                         help='replay old and rebound Mesa uniform snapshots in every domain')
    parser.add_argument('--uniform-stage', choices=tuple(UNIFORM_TARGETS),
                        help='select the uniform recovery stage (default gs)')
    fixture.add_argument('--recovery', action='store_true',
                        help='run 15 normal/fault/cancel/healthy records instead of three Stage A records')
    parser.add_argument('--resource-bounds', action='store_true',
                        help='require the combined GSS7/GJP6 bounded resource model')
    parser.add_argument('--bounded-draw', action='store_true',
                        help='select vertex, uniform and texel bounds on an ordinary buffer texture draw')
    parser.add_argument('--short-uniforms', action='store_true',
                        help='exclude the last UBO word in each stage of the bounded draw')
    args = parser.parse_args()
    if args.short_uniforms and not args.bounded_draw:
        parser.error('--short-uniforms requires --bounded-draw')
    if args.bounded_draw and (not args.resource_bounds or args.ordinary_buffer_textures is None):
        parser.error('--bounded-draw requires --resource-bounds and --ordinary-buffer-textures')
    if args.resource_bounds and not args.verilator:
        parser.error('--resource-bounds requires --verilator')
    attachmentless_sample_mode = None
    if args.attachmentless_patch_samples is not None:
        if not args.verilator:
            parser.error('--attachmentless-patch-samples requires --verilator')
        attachmentless_sample_mode = args.attachmentless_patch_samples.bit_length() - 1
    ordinary_arrays = args.ordinary_sampler_arrays or args.ordinary_sampler_array_attributes
    precision_recovery = args.ordinary_stage_precision_recovery is not None
    ordinary_draw = (args.ordinary_draw or args.ordinary_gs_draw or args.ordinary_stage_precision_recovery or
                     args.ordinary_attribute_capacity or args.ordinary_indexed_blend or args.ordinary_signed_indexed_blend or
                     args.ordinary_advanced_blend or
                     ordinary_arrays or args.ordinary_buffer_textures or args.ordinary_stage_precision or
                     args.ordinary_multisample_textures or args.ordinary_layered_textures or
                     args.ordinary_gather_textures or args.ordinary_projective_textures or
                     args.ordinary_projective_shadow_textures or args.ordinary_shadow_gather_textures or
                     args.ordinary_volume_textures or args.ordinary_volume_offsets or args.ordinary_volume_gradients or
                     args.ordinary_volume_offset_recovery or
                     args.ordinary_border_textures or args.ordinary_compressed_textures or args.ordinary_texture_extents or
                     ('triangle' if args.ordinary_volume_extent or args.ordinary_varying_capacity
                      or attachmentless_sample_mode is not None else None))
    sampler_arrays = args.sampler_arrays or ordinary_arrays is not None or args.ordinary_varying_capacity
    stage_precision = args.ordinary_stage_precision is not None or precision_recovery
    buffer_textures = args.buffer_textures or args.ordinary_buffer_textures is not None or stage_precision
    multisample_textures = args.multisample_textures or args.ordinary_multisample_textures is not None
    layered_textures = args.layered_textures or args.ordinary_layered_textures is not None
    projective_textures = args.ordinary_projective_textures is not None
    projective_shadow_textures = args.ordinary_projective_shadow_textures is not None
    volume_recovery = args.ordinary_volume_offset_recovery is not None
    if args.cancel_held_read and not (args.verilator and
            (precision_recovery or volume_recovery or args.compressed_read_fault_recovery)):
        parser.error('--cancel-held-read requires --verilator and a fragment read recovery recipe')
    volume_textures = ('gradient' if args.ordinary_volume_gradients else
                       'offset' if args.ordinary_volume_offsets or volume_recovery else
                       args.ordinary_volume_textures is not None)
    gather_textures = args.gather_textures or args.ordinary_gather_textures is not None or projective_textures
    compressed_textures = args.ordinary_compressed_textures is not None
    texture_extents = 'volume' if args.ordinary_volume_extent else args.ordinary_texture_extents is not None
    shadow_gather_textures = args.ordinary_shadow_gather_textures is not None
    border_textures = args.border_textures or args.ordinary_border_textures is not None
    indexed_blend = 'signed' if args.ordinary_signed_indexed_blend else args.ordinary_indexed_blend is not None
    if args.ordinary_signed_indexed_blend and (not args.verilator or args.build_only):
        parser.error('--ordinary-signed-indexed-blend requires a live --verilator model')
    advanced_blend = (args.advanced_blend_equation or 'multiply') if args.ordinary_advanced_blend else None
    if not advanced_blend and (args.advanced_blend_equation or args.advanced_blend_srgb or args.advanced_blend_barrier):
        parser.error('advanced blend options require --ordinary-advanced-blend')
    if args.joint_then_sample and (not (args.verilator and advanced_blend) or
                                  args.advanced_blend_barrier or args.build_only):
        parser.error('--joint-then-sample requires --verilator and one --ordinary-advanced-blend draw')
    if args.joint_sample_inputs and (not (args.verilator and advanced_blend) or
                                     args.advanced_blend_srgb or args.advanced_blend_barrier or
                                     args.build_only):
        parser.error('--joint-sample-inputs requires --verilator and one linear --ordinary-advanced-blend draw')
    if (args.joint_dither is not None or args.joint_alpha_to_coverage) and (
            args.joint_sample_inputs != 'qualifiers' or advanced_blend != 'multiply' or args.joint_then_sample):
        parser.error('joint dither and alpha-to-coverage require --joint-sample-inputs and one multiply draw')
    if args.reuse_shared_model and not (args.build_only and args.shared_model):
        parser.error('--reuse-shared-model requires --build-only and --shared-model')
    if args.shard_cache is not None and not args.build_only:
        parser.error('--shard-cache requires --build-only')
    if args.ordinary_patch_layout:
        if ordinary_draw is None or not args.gjp4_profile or args.build_only:
            parser.error('--ordinary-patch-layout requires an ordinary Gallium draw and --gjp4-profile')
        if args.cross_context or args.with_companion:
            parser.error('--ordinary-patch-layout accepts one ordinary Gallium draw')
        args.patch_recipe = args.ordinary_patch_layout
        args.patch_endpoints = True
    if args.tessellation_mode and not args.ordinary_patch_layout:
        parser.error('--tessellation-mode requires --ordinary-patch-layout')
    if args.tessellation_mode == BOUNDING_BOX_MODE and args.ordinary_patch_layout != 'mixed':
        parser.error('the bounding-box fixture needs --ordinary-patch-layout mixed for its eight patch components')
    if args.tessellation_mode in DYNAMIC_LEVEL_MODES:
        level_index = DYNAMIC_LEVEL_MODES[args.tessellation_mode]
        if level_index >= DEFINED_OUTER_LEVEL_COUNTS[MESA_DOMAINS.index(ordinary_draw)]:
            parser.error('outer tessellation level is undefined for the draw domain')
    if args.ordinary_index_bytes != 1 and not args.ordinary_patch_layout:
        parser.error('--ordinary-index-bytes requires --ordinary-patch-layout for array draws or wide indices')
    if args.ordinary_instanced_patches:
        args.ordinary_two_patches = True
    if args.ordinary_two_patches and (not args.ordinary_patch_layout or args.ordinary_index_bytes != 1 or
                                      args.tessellation_mode is not None or args.ordinary_attribute_capacity is not None):
        parser.error('--ordinary-two-patches requires an ordinary full or mixed patch draw with 8-bit indices')
    if args.tessellation_mode in TRIANGLE_FAN_MODES and ordinary_draw != 'triangle':
        parser.error('triangle-fan coordinate modes require an ordinary triangle draw')
    if args.tessellation_mode in QUAD_FAN_MODES and ordinary_draw != 'quad':
        parser.error('quad-fan coordinate modes require an ordinary quad draw')
    if args.tessellation_mode in POINT_COORDINATE_MODES and ordinary_draw not in ('triangle', 'quad'):
        parser.error('ordered point coordinates require an ordinary triangle or quad draw')
    if args.tessellation_mode in FRACTIONAL_COORDINATE_MODES and ordinary_draw not in ('triangle', 'quad'):
        parser.error('fractional coordinates require an ordinary triangle or quad draw')
    if args.uniform_stage and not args.original_uniform_recovery:
        parser.error('--uniform-stage requires --original-uniform-recovery')
    if args.original_uniform_rebind and (not args.gjp4_profile or args.build_only):
        parser.error('--original-uniform-rebind requires a GJP4 replay')
    if args.with_companion and (not args.patch_recipe or args.build_only):
        parser.error('--with-companion requires an original full or mixed patch replay recipe')
    if args.patch_endpoints and (not args.gjp4_profile or not args.patch_recipe or args.build_only):
        parser.error('--patch-endpoints requires an original GJP4 patch capacity recipe')
    if args.cross_context and (not args.patch_endpoints or args.with_companion):
        parser.error('--cross-context requires original GJP4 patch endpoints without a compute companion')
    paired = args.original_paired or args.with_companion
    if args.companion_read_stage and (not paired or args.build_only):
        parser.error('--companion-read-stage requires an original paired replay recipe')
    if args.hold_companion_read and (not paired or not args.gjp4_profile or args.companion_read_stage):
        parser.error('--hold-companion-read requires a paired GJP4 replay without --companion-read-stage')
    if args.companion_read_fault and not (args.companion_read_stage or args.hold_companion_read):
        parser.error('--companion-read-fault requires --companion-read-stage or --hold-companion-read')
    if args.paired_recovery and (not (args.hold_companion_read and args.patch_endpoints) or args.companion_read_fault):
        parser.error('--paired-recovery requires --patch-endpoints and --hold-companion-read with healthy compute')
    if args.hold_patch_reply and (not (args.hold_companion_read and args.patch_endpoints) or
                                 args.paired_recovery or args.companion_read_fault):
        parser.error('--hold-patch-reply requires --patch-endpoints and --hold-companion-read with healthy compute')
    if args.patch_reply_recovery and (not args.hold_patch_reply or
            (args.patch_reply_recovery == 'reject-during-cancel' and args.hold_patch_reply != 'evaluation-read')):
        parser.error('--patch-reply-recovery requires a held patch reply; reject-during-cancel requires a TES read')
    if args.patch_compute_first and not args.hold_patch_reply:
        parser.error('--patch-compute-first requires --hold-patch-reply')
    feedback_append = args.original_feedback_append is not None
    feedback_capture = args.original_feedback is not None or feedback_append
    selected_domain = ordinary_draw or args.original_feedback or args.original_feedback_append
    ordinary_domain = MESA_DOMAINS.index(selected_domain) if selected_domain else None
    textures = (args.checked_textures or buffer_textures or gather_textures or layered_textures
                or multisample_textures or border_textures or sampler_arrays or shadow_gather_textures or
                compressed_textures or volume_textures or projective_shadow_textures or texture_extents)
    if compressed_textures and not args.verilator:
        parser.error('--ordinary-compressed-textures requires --verilator')
    if texture_extents and not args.verilator:
        parser.error('ordinary texture extent cases require --verilator')
    if projective_textures and not args.verilator:
        parser.error('--ordinary-projective-textures requires --verilator')
    if projective_shadow_textures and not args.verilator:
        parser.error('--ordinary-projective-shadow-textures requires --verilator')
    if volume_textures and not args.verilator:
        parser.error('projective 3D mip draws require --verilator')
    if args.compressed_format_set is not None and not compressed_textures:
        parser.error('--compressed-format-set requires --ordinary-compressed-textures')
    gjp5 = textures or indexed_blend or advanced_blend or attachmentless_sample_mode is not None
    if args.verilator and (args.build_only or not (gjp5 or args.ordinary_gs_draw)):
        parser.error('--verilator requires a prepared Verilator executor and a GJP5 replay')
    pixel_mask = args.original_pixel_mask or textures or ordinary_domain is not None
    attribute_capacity = (args.original_attribute_capacity or args.ordinary_attribute_capacity is not None or
                          args.ordinary_sampler_array_attributes is not None or args.ordinary_varying_capacity)
    mesa = bool(args.original_mesa or args.original_uniform_recovery or args.original_vertex_mutation or
                args.patch_recipe or args.original_paired or args.original_instance_divisor or pixel_mask or
                attribute_capacity or args.original_uniform_rebind)
    if args.gjp3_profile and (not mesa or args.build_only or pixel_mask):
        parser.error('--gjp3-profile requires a single-sample original Mesa replay recipe')
    if args.gjp4_profile and (args.build_only or not mesa):
        parser.error('--gjp4-profile requires an original Mesa replay recipe')
    if gjp5 and (args.build_only or args.gjp3_profile or args.gjp4_profile):
        parser.error('the selected fixture requires GJP5 replay')
    if args.full_capacity and (args.build_only or not (args.gjp4_profile or feedback_capture)):
        parser.error('--full-capacity requires a GJP4 replay recipe')
    require(0 < args.timeout <= 86400 and args.jobs > 0, 'invalid geometry timeout or C++ job count')
    dut = args.dut_dir.resolve(strict=True)
    if args.build_only:
        build_executor(args.executor_build.resolve(), dut, args.jobs, args.shard_opt,
                       args.link_flag, args.shared_model, reuse_shared_model=args.reuse_shared_model,
                       shard_cache=args.shard_cache)
        return
    run(args.executor_build.resolve(strict=True), dut, args.timeout, args.recovery, resource_bounds=args.resource_bounds,
        bounded_draw=args.bounded_draw, short_uniforms=args.short_uniforms,
        mesa=mesa,
        uniform_recovery=args.original_uniform_recovery, uniform_stage=args.uniform_stage or 'gs',
        vertex_mutation=args.original_vertex_mutation, patch_recipe=args.patch_recipe,
        paired=paired, companion_read_stage=args.companion_read_stage, companion_read_fault=args.companion_read_fault,
        instance_divisor=args.original_instance_divisor, pixel_mask=pixel_mask,
        gjp3_profile=args.gjp3_profile, gjp4_profile=args.gjp4_profile or feedback_capture,
        ordinary_domain=ordinary_domain, feedback_capture=feedback_capture, feedback_append=feedback_append,
        full_capacity=args.full_capacity, attribute_capacity=attribute_capacity,
        uniform_rebind=args.original_uniform_rebind, patch_endpoints=args.patch_endpoints,
        cross_context=args.cross_context, hold_companion_read=args.hold_companion_read,
        tessellation_mode=args.tessellation_mode, paired_recovery=args.paired_recovery,
        hold_patch_reply=args.hold_patch_reply, patch_reply_recovery=args.patch_reply_recovery,
        patch_compute_first=args.patch_compute_first, ordinary_index_bytes=args.ordinary_index_bytes,
        ordinary_two_patches=args.ordinary_two_patches, instanced_patches=args.ordinary_instanced_patches,
        full_input_patch=args.ordinary_full_input_patch, checked_textures=args.checked_textures,
        buffer_textures=buffer_textures, gather_textures=gather_textures, layered_textures=layered_textures,
        multisample_textures=multisample_textures, border_textures=border_textures,
        shadow_gather_textures=shadow_gather_textures, compressed_textures=compressed_textures,
        compressed_read_fault=args.compressed_read_fault, compressed_recovery=args.compressed_read_fault_recovery,
        compressed_format_set=args.compressed_format_set,
        sampler_arrays=sampler_arrays, indexed_blend=indexed_blend, advanced_blend=advanced_blend,
        advanced_srgb=args.advanced_blend_srgb, advanced_barrier=args.advanced_blend_barrier, verilator=args.verilator,
        producer_memory_mib=args.producer_memory_mib, projective_textures=projective_textures,
        volume_textures=volume_textures, projective_shadow_textures=projective_shadow_textures,
        wide_raster_shape=args.wide_raster_shape,
        polygon_offset=args.polygon_offset, texture_extents=texture_extents,
        varying_capacity=args.ordinary_varying_capacity, joint_then_sample=args.joint_then_sample,
        joint_sample_inputs=args.joint_sample_inputs, joint_dither=args.joint_dither,
        joint_alpha_to_coverage=args.joint_alpha_to_coverage,
        attachmentless_sample_mode=attachmentless_sample_mode,
        ordinary_gs_draw=args.ordinary_gs_draw, stage_precision=stage_precision, precision_recovery=precision_recovery,
        volume_recovery=volume_recovery, cancel_held_read=args.cancel_held_read)
    if attachmentless_sample_mode is not None:
        print(f'Attachmentless Gallium PATCHES at {args.attachmentless_patch_samples} samples verified '
              'private frame state, memory guards, retirement and cleanup.')
    elif args.joint_then_sample:
        patches = 'sample-shaded PATCHES' if args.joint_sample_inputs else 'PATCHES'
        print(f'Original Gallium {patches} and sample-qualified draws verified pixels, retained memory, '
              'and acknowledged retirement and cleanup in one protected context.')
    elif args.joint_alpha_to_coverage:
        target = 'RGBA32F' if args.joint_dither is None else f'RGBA8 with dither {args.joint_dither}'
        print(f'Original Gallium {ordinary_draw} PATCHES verified alpha-to-coverage and shader masking on '
              f'{target}, allocation guards and acknowledged cleanup on GJP6.')
    elif args.joint_dither is not None:
        print(f'Original Gallium {ordinary_draw} PATCHES matched RGBA8 multiply blending with dither '
              f'{args.joint_dither}, allocation guards and cleanup on GSS7/GJP6.')
    elif args.joint_sample_inputs == 'minimum':
        print(f'Original Gallium {ordinary_draw} PATCHES matched per-sample interpolation during {advanced_blend} '
              'blending and verified allocation guards, retirement and cleanup on GJP6.')
    elif args.joint_sample_inputs:
        print(f'Original Gallium {ordinary_draw} PATCHES matched sample IDs, positions, masks and dynamic interpolation '
              f'during {advanced_blend} blending and verified allocation guards, retirement and cleanup on GJP6.')
    elif indexed_blend:
        print(f'Original Gallium {ordinary_draw} PATCHES draw verified indexed blend, '
              'four mixed-format multisampled attachments, allocation guards and acknowledged retirement.')
    elif args.advanced_blend_barrier:
        format_name = 'sRGB' if args.advanced_blend_srgb else 'RGBA32F'
        print(f'Original Gallium {ordinary_draw} PATCHES verified consecutive {advanced_blend} draws, '
              f'a framebuffer barrier and prior {format_name} samples in one protected context.')
    elif advanced_blend:
        format_name = 'sRGB' if args.advanced_blend_srgb else 'RGBA32F'
        print(f'Original Gallium {ordinary_draw} PATCHES draw verified {advanced_blend}, '
              f'{format_name} multisampled pixels, allocation guards and acknowledged retirement.')
    elif args.cancel_held_read:
        resource = '3D mip' if volume_recovery else 'precision input' if precision_recovery else 'compressed mip'
        print(f'Original Gallium {ordinary_draw} PATCHES verified cancellation at a held {resource} read, '
              'reset notification, drain, unchanged attachments and healthy reuse on the same device.')
    elif volume_recovery:
        print(f'Original Gallium {ordinary_draw} PATCHES preserved attachments on an FS volume read fault '
              'and reused the original 3D mip on the same device.')
    elif precision_recovery:
        print(f'Ordinary Gallium {ordinary_draw} PATCHES verified the FS precision read fault, preserved '
              'both sets of attachments on failure and repeated all five stages on the same device.')
    elif stage_precision:
        print(f'Ordinary Gallium {ordinary_draw} PATCHES verified fused and precise arithmetic in all five stages.')
    elif args.compressed_read_fault_recovery:
        print(f'Original Gallium {ordinary_draw} PATCHES draws verified fragment compressed read fault retirement '
              'and healthy reuse of the compressed source on one DUT.')
    elif args.compressed_read_fault:
        print(f'Original Gallium {ordinary_draw} PATCHES draw propagated the fragment compressed read fault, '
              'preserved four multisampled attachments and acknowledged retirement.')
    elif args.ordinary_gs_draw:
        print(f'Original Gallium {ordinary_draw} ordinary GS draw verified pixels, allocation guards, '
              'retirement and cleanup through the joint route.')
    elif compressed_textures:
        print(f'Original Gallium {ordinary_draw} PATCHES draw verified five compressed mip views, '
              'four multisampled color attachments and acknowledged retirement.')
    elif args.ordinary_sampler_array_attributes:
        print(f'Original Gallium {ordinary_draw} PATCHES draw checked all 16 vertex attributes, 16 sampler bindings '
              'and 12 uniform blocks per graphics stage, four multisampled attachments and retirement.')
    elif args.ordinary_varying_capacity:
        print('Original Gallium triangle PATCHES draw checked 60 linked GS/FS components, 16 vertex attributes and bindings, '
              '16 samplers and 12 uniform blocks per stage, four multisampled attachments and '
              'acknowledged retirement.')
    elif texture_extents:
        shape = ('256×256×256 RGBA8' if texture_extents == 'volume' else
                 ('2048×2048 ASTC 2D', '256-layer stencil array', '2048×2048 ASTC cube')[ordinary_domain])
        print(f'Original Gallium {ordinary_draw} PATCHES draw checked {shape} last texels, '
              'four multisampled attachments and acknowledged retirement.')
    elif projective_textures:
        print(f'Original Gallium {ordinary_draw} PATCHES draw verified five projected 2D samples, '
              'four multisampled color attachments and acknowledged retirement.')
    elif projective_shadow_textures:
        print(f'Original Gallium {ordinary_draw} PATCHES draw verified five projected depth comparisons, '
              'four multisampled color attachments and acknowledged retirement.')
    elif volume_textures:
        print(f'Original Gallium {ordinary_draw} PATCHES draw verified five projected 3D mip samples, '
              'four multisampled color attachments and acknowledged retirement.')
    elif ordinary_domain is not None and textures:
        print(f'Original Gallium {ordinary_draw} PATCHES draw checked stage texture bindings, '
              'four multisampled color attachments and acknowledged device retirement.')
    elif args.buffer_textures:
        print('Original Mesa checked five-stage buffer fetch and size, MRT4 samples and '
              'acknowledged retirement across all three domains.')
    elif args.gather_textures:
        print('Original Mesa checked five-stage 2D gather and both offset forms, MRT4 samples and '
              'acknowledged retirement across all three domains.')
    elif args.layered_textures:
        print('Original Mesa checked cube-array gather and sampling and unsigned stencil array fetch, '
              'MRT4 samples and acknowledged retirement across all three domains.')
    elif args.multisample_textures:
        print('Original Mesa checked 2D multisample and array fetches and size queries, '
              'MRT4 samples and acknowledged retirement across all three domains.')
    elif args.border_textures:
        print('Original Mesa checked nearest and linear border samples and unsigned border gathers, '
              'MRT4 samples and acknowledged retirement across all three domains.')
    elif args.sampler_arrays:
        print('Original Mesa checked the selected sampler array elements on all five linked graphics stages, '
              'MRT4 samples and acknowledged retirement across all three domains.')
    elif args.checked_textures:
        print('Original Mesa checked 96 stage bindings, VS, TCS, TES, GS and FS texture outputs, '
              'MRT4 samples and acknowledged retirement across all three domains.')
    elif args.patch_reply_recovery:
        print(f'Original Mesa geometry DUT exercised {args.patch_reply_recovery} for held {args.hold_patch_reply} '
              'replies across all three domains with independent compute retirement, healthy replay without reset, '
              'MRT4 checks and acknowledged cleanup.')
    elif args.patch_compute_first:
        print(f'Original Mesa geometry DUT retired compute while the {args.hold_patch_reply} patch SRAM replies '
              'were still held in all three domains. MRT4, guards and acknowledged cleanup passed.')
    elif args.hold_patch_reply:
        print(f'Original Mesa geometry DUT held and drained {args.hold_patch_reply} patch SRAM replies in all '
              'three domains. The geometry fences retired while the independent compute reads were held. '
              'MRT4, guards and acknowledged cleanup passed.')
    elif args.paired_recovery:
        print(f'Original Mesa geometry DUT passed {PAIRED_RECOVERY_RECORDS} {args.patch_recipe} patch records '
              'with a held independent compute owner, physical VS input and TES uniform read faults, '
              'paired reset drain, healthy reuse, MRT4 checks and acknowledged cleanup')
    elif args.cross_context:
        print(f'Original Mesa geometry DUT passed {CONTEXT_SWITCH_RECORDS} {args.patch_recipe} patch records '
              'alternating two Sv32 roots with a shared TES read VA, physical faults, reset drain, '
              'independent MRT4 images, healthy reuse and acknowledged cleanup')
    elif args.hold_companion_read:
        outcome = 'with a physical argument read fault' if args.companion_read_fault else 'successfully'
        print('Original Mesa geometry DUT retired the geometry fences across all three domains with the compute '
              f'read still held. Compute then retired {outcome}. MRT4, guards and acknowledged cleanup passed.')
    elif args.original_uniform_recovery:
        stage = (args.uniform_stage or 'gs').upper()
        print(f'Original Mesa geometry DUT passed 27 records with {stage} uniform-data faults, '
              'reset drain, MRT4 guards, healthy reuse and acknowledged cleanup')
    elif args.original_uniform_rebind:
        print('Original Mesa geometry DUT passed six uniform snapshot records across all 72 API bindings with '
              'exact shared TCS/TES views, '
              'binding 71 rebind, independent MRT4 images, GNZ3 retirement and acknowledged cleanup')
    elif args.original_vertex_mutation:
        print('Original Mesa geometry DUT passed six VS mutation records with independently checked MRT4 changes, '
              'physical guards, actual GNZ3 retirement and acknowledged cleanup')
    elif args.ordinary_patch_layout:
        attributes = ' and all 16 vertex attributes' if attribute_capacity else ''
        topology = f', {args.tessellation_mode} tessellation and verified GS primitive counts' if args.tessellation_mode else ''
        inputs = 'both patches with 32 indexed inputs each' if args.ordinary_two_patches else (
            'all 32 indexed inputs' if args.ordinary_index_bytes else 'all 32 consecutive array vertices')
        if args.ordinary_instanced_patches:
            inputs += ' across three instances with divisor two'
        if args.ordinary_full_input_patch:
            inputs += ' and all 64 original VS output components per input vertex'
        print(f'Original Gallium {ordinary_draw} PATCHES draw passed the {args.patch_recipe} TES layout '
              f'with {inputs}{attributes}{topology}, four 4× MSAA attachments, independent image checks '
              'and acknowledged cleanup')
    elif args.patch_endpoints:
        companion = 'independent compute retirement, ' if paired else ''
        print(f'Original Mesa geometry DUT passed nine {args.patch_recipe} patch endpoint records with '
              f'dynamic TES selectors, TES-only source mutation, {companion}'
              'independent MRT4 images and acknowledged cleanup')
    elif args.patch_recipe:
        components, vertices, per_patch = PATCH_LAYOUTS[args.patch_recipe]
        hold = f'{args.companion_read_stage.upper()} default-uniform read' if args.companion_read_stage else 'image write'
        retirement = 'compute fault retirement' if args.companion_read_fault else 'compute retirement'
        companion = f'independent {retirement} during each held {hold}, ' if args.with_companion else ''
        print(f'Original Mesa geometry DUT passed three {vertices}-by-{components} dynamic patch records '
              f'with {per_patch} per-patch components, {companion}MRT4 image checks, physical guards, '
              'actual GNZ3 retirement and acknowledged cleanup')
    elif args.original_instance_divisor:
        print('Original Mesa geometry DUT passed instance divisor replay in all three domains, four MRTs, '
              'physical guards, actual retirement and cleanup')
    elif args.original_attribute_capacity:
        print('Original Mesa geometry DUT passed all 16 vertex attribute slots in all three domains, four MRTs, '
              'physical guards, actual retirement and cleanup')
    elif args.original_mesa:
        print('Original Mesa geometry DUT passed indexed PATCHES, three domains, four MRTs, 65 views per owner, '
              'physical guards, actual retirement and cleanup; clock/FPS=false')
    elif args.original_paired:
        compute = 'compute fault' if args.companion_read_fault else 'compute'
        print(f'Original Mesa geometry DUT passed all three paired domains, independent {compute} and GNZ3 '
              'retirement under one Sv32 root, four MRTs, physical guards and acknowledged cleanup')
    elif ordinary_draw:
        vertex_inputs = ' with all 16 vertex attribute slots' if attribute_capacity else ''
        print(f'Ordinary Gallium {ordinary_draw} draw{vertex_inputs} passed four multisample attachments, '
              'GNZ3 retirement, the application fence wait and acknowledged cleanup')
    elif feedback_append:
        print(f'Original Mesa {selected_domain} restored the GJP4 checkpoint and appended a second draw '
              'with exact GS bytes, application fences and acknowledged cleanup')
    elif args.original_feedback:
        print(f'Original Mesa {args.original_feedback} feedback passed GTF1 on GJP4, raw GS bytes, '
              'four multisample attachments, application fence and acknowledged cleanup')
    elif args.original_pixel_mask:
        print('Original Mesa GS pixel masks passed all three domains, independent 4x sample images on four MRTs, '
              'physical guards, GNZ3 retirement and acknowledged cleanup')
    elif args.recovery:
        print('Synthetic Stage B geometry recovery DUT passed 15 records, exact faults/cancel, physical guards, '
              'actual retirement and cleanup; originalMesa=false uniformData=false clock/FPS=false')
    else:
        print('Synthetic Stage A geometry DUT passed three records, physical guards, actual retirement and cleanup; '
              'originalMesa=false clock/FPS=false')


if __name__ == '__main__':
    main()
