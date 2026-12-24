#!/usr/bin/env python3
"""Build/check fixed native or compute executors for an existing complete owner DUT."""
import argparse
from contextlib import ExitStack
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True

import build_native_flashsim as builder
import prepare_native_owner_flashsim as owner
import qualify_native_product_compiled as common
import qualify_native_product_flashsim as flash
from owner_resource_contract import (COMPUTE_STAGE, FULL_COMPUTE_CONTRACTS, PROFILE as FULL_PROFILE,
    SAMPLE_PROFILE, SAMPLE_COVERAGE_PROFILE, SAMPLE_INTERPOLATION_PROFILE,
    NATIVE_SAMPLE_FACTORY_CONTRACTS, IMAGE_FLOAT_PROFILE, SAMPLE_FACTORY_CONTRACTS, SAMPLE_RASTER_MASK_PROFILE,
    SAMPLE_PIXEL_MASK_PROFILE, SAMPLE_CENTER_COVERAGE_PROFILE, TESSELLATION_UNIFORM_PROFILE, TESSELLATION_UNIFORM_STAGE)

ROOT = Path(__file__).resolve().parents[1]
BLIT_KIND = 'framebuffer-blit-sample'
INDIRECT_KIND = 'compute-indirect'
KINDS = ('native', 'compute', 'native-sample', 'native-sample-graphics', BLIT_KIND, INDIRECT_KIND)
SAMPLE_KINDS = ('native-sample', 'native-sample-graphics')
SAMPLE_FACTORY_KINDS = (*SAMPLE_KINDS, BLIT_KIND)
SHARED = ('scripts/native_owner_runtime.hpp', 'scripts/native_owner_capture.hpp',
          'scripts/owner_factory.hpp',
          'driver/gpu_abi.h', 'driver/opengpu_compute_resource_abi.h', 'driver/opengpu_formats.h',
          'driver/opengpu_shader_resources.h',
          'driver/opengpu_native_binned_host_abi.h', 'driver/opengpu_protected_tessellation_joint_abi.h',
          'driver/opengpu_native_sample_transport_abi.h',
          'driver/opengpu_protected_tessellation_joint_geometry_abi.h',
          'driver/opengpu_transform_feedback_abi.h')
DEFAULT_DEPENDENCIES = ('scripts/flashsim_native/VGpuHostSystemAxi.h',
    'scripts/flashsim_native/verilated.h', 'scripts/native_host_simulation.hpp',
    'scripts/native_execution_progress.hpp', 'scripts/native_frame_axi.hpp',
    'scripts/native_frame_fixture.hpp')
CHECKERS = ('scripts/prepare_owner_executor.py', 'scripts/build_native_flashsim.py',
    'scripts/run_owner_bounded.py', 'scripts/owner_process_memory.py', 'scripts/owner_process_lifetime.py',
    'scripts/prepare_native_owner_flashsim.py', 'scripts/qualify_native_product_flashsim.py',
    'scripts/qualify_native_product_compiled.py')
COMPUTE_CHECKERS = (
    'scripts/compute_reservation_wait.py', 'scripts/test_compute_reservation_wait.py',
    'scripts/owner_resource_contract.py', 'scripts/compute_owner_protocol.py',
    'scripts/compute_owner_controller.py', 'scripts/compute_owner_oracle.py',
    'scripts/compute_owner_cases.py', 'scripts/compute_counter_source.py', 'scripts/compute_owner_inputs.py',
    'scripts/compute_image_cases.py', 'scripts/compute_image_source.py', 'scripts/compute_image_reset.py',
    'scripts/compute_contended_image_cases.py', 'scripts/test_compute_contended_image_cases.py',
    'scripts/test_compute_contended_image_source.py',
    'scripts/compute_mixed_atomic_cases.py', 'scripts/test_compute_mixed_atomic_cases.py',
    'scripts/compute_mixed_atomic_source.py', 'scripts/test_compute_mixed_atomic_source.py',
    'scripts/compute_storage_atomic_cases.py', 'scripts/compute_storage_atomic_source.py',
    'scripts/compute_atomic_order.py', 'scripts/test_compute_atomic_order.py',
    'scripts/compute_global_atomic_cases.py', 'scripts/test_compute_global_atomic_cases.py',
    'scripts/compute_global_atomic_source.py', 'scripts/test_compute_global_atomic_source.py',
    'scripts/test_compute_cached_kernarg.py',
    'scripts/compute_cache_alias_cases.py', 'scripts/test_compute_cache_alias_cases.py',
    'scripts/compute_cache_alias_source.py', 'scripts/test_compute_cache_alias_source.py',
    'scripts/compute_cache_alias_observation.py', 'scripts/test_compute_cache_alias_observer.py',
    'scripts/test_compute_cache_alias_observer.cpp',
    'scripts/compute_cache_alias_recovery.py', 'scripts/test_compute_cache_alias_recovery.py',
    'scripts/compute_uc_cache_alias_cases.py', 'scripts/compute_uc_cache_alias_source.py',
    'scripts/test_compute_uc_cache_alias.py', 'scripts/compute_uc_cache_alias_recovery.py',
    'scripts/test_compute_uc_cache_alias_recovery.py',
    'scripts/compute_l1_publication_cases.py', 'scripts/compute_l1_publication_source.py',
    'scripts/compute_l1_publication.py', 'scripts/compute_l1_publication_controller.py',
    'scripts/compute_p12_counter_cases.py', 'scripts/compute_p12_counter_source.py',
    'scripts/test_compute_p12_counter.py',
    'scripts/compute_p12_shared_cases.py', 'scripts/compute_p12_shared_source.py',
    'scripts/test_compute_p12_shared.py',
    'scripts/compute_p12_texture_cases.py', 'scripts/compute_p12_texture_source.py',
    'scripts/test_compute_p12_texture.py',
    'scripts/test_compute_reservation_admission.py',
    'driver/tests/opengpu_compute_reservation_admission_test.c',
    'scripts/compute_global_host_producer.py',
    'scripts/compute_global_host_inputs.py',
    'scripts/test_compute_global_host_inputs.py',
    'scripts/compute_storage_atomic_controller.py',
    'scripts/compute_storage_atomic_delay.py', 'scripts/test_compute_storage_atomic_delay.py',
    'scripts/compute_storage_recovery.py', 'scripts/compute_storage_recovery_controller.py',
    'scripts/compute_global_recovery.py', 'scripts/compute_global_recovery_controller.py',
    'scripts/test_compute_global_recovery.py',
    'scripts/compute_global_accepted_recovery.py', 'scripts/test_compute_global_accepted_recovery.py',
    'scripts/compute_storage_accepted_recovery.py', 'scripts/test_compute_storage_accepted_recovery.py',
    'scripts/compute_image_accepted_recovery.py', 'scripts/test_compute_image_accepted_recovery.py',
    'scripts/test_compute_storage_recovery.py', 'scripts/test_native_frame_axi.cpp',
    'scripts/test_compute_storage_atomic_delay.cpp',
    'scripts/compute_indirect_oracle.py',
    'scripts/test_gallium_compute_atomics.py',
    'scripts/qualify_compute_owner.py', 'scripts/owner_process_lifetime.py',
    'scripts/native_sample_compiler_inputs.py', 'scripts/native_sample_graphics_inputs.py',
    'scripts/native_sample_owner_protocol.py', 'scripts/apply_mesa_uniform_index_patch.py',
    'scripts/test_gallium_compute_host.py', 'scripts/test_gallium_compute_uniforms.py',
    'scripts/test_gallium_compute_shared.py', 'scripts/test_gallium_atomic_counter.py',
    'scripts/test_gallium_typed_images.py',
    'scripts/test_gallium_image_atomics.py',
    'scripts/test_compute_host.py', 'scripts/stage_mesa_shared_memory.py',
    'scripts/stage_mesa_buffer_txf_mask.py')
INDIRECT_CHECKERS = (
    'scripts/compute_indirect_protocol.py', 'scripts/compute_indirect_phase_protocol.py',
    'scripts/compute_indirect_sources.py', 'scripts/compute_indirect_oracle.py',
    'scripts/compute_indirect_controller.py', 'scripts/qualify_compute_indirect_owner.py',
    'scripts/test_gallium_compute_indirect_host.py', 'scripts/test_compute_indirect_owner.py',
    'scripts/test_compute_indirect_protocol.py', 'scripts/test_compute_indirect_capture.py',
    'scripts/test_compute_indirect_capture.cpp', 'scripts/test_compute_owner_phase.cpp')
COMPUTE_PRODUCER_ROOTS = (
    'userspace/tests/compute_global_host.c',
    'userspace/tests/compute_host_frontend.c', 'userspace/tests/compute_host_gallium_stubs.c',
    'userspace/tests/cs_graphics_unused_stubs.c', 'userspace/tests/cs_glsl_frontend.cpp',
    'userspace/gallium/opengpu_context.c', 'userspace/gallium/opengpu_screen.c',
    'userspace/gallium/opengpu_cs_emit.c', 'userspace/gallium/opengpu_fs_emit.c',
    'userspace/gallium/opengpu_vs_emit.c', 'userspace/pipe_opengpu.c', 'userspace/opengpu.c',
    'driver/tests/opengpu_compute_reservation_fixture.c',
    'driver/tests/opengpu_compute_host_fixture.c', 'driver/opengpu_compute.c',
    'driver/opengpu_hw.c', 'driver/opengpu_device.h', 'driver/opengpu_memory.c',
    'driver/opengpu_visibility_query.c',
    'driver/opengpu_scheduler.c', 'driver/opengpu_admission.c', 'driver/opengpu_drm_device.c')
COMPUTE_GENERATED_INCLUDES = frozenset((
    'compute_host_test_profile.inc', 'compute_host_fault_under_test.inc',
    'compute_host_visibility_command.inc',
    *(f'compute_host_{name}_under_test.inc' for name in
      ('bind', 'context', 'context_lifetime', 'memory', 'query', 'run', 'events', 'lookup',
       'wait_reservation', 'ioctl', 'scheduler', 'admission', 'gem', 'visibility')),
    *(f'compute_host_hw_{name}_under_test.inc' for name in
      ('fault_record', 'job_id', 'reset_pending', 'reset_request', 'reset_notify', 'complete', 'timeout', 'abort', 'result_error', 'drain', 'irq', 'enable_irqs',
       'quiesce', 'kick', 'set_satp', 'activate_locked', 'busy', 'wait_idle', 'activate', 'enable',
       'disable', 'flush', 'flush_asid', 'submit', 'visibility_submit', 'invalidate', 'invalidate_validate',
       'invalidate_sync', 'invalidate_async', 'snapshot_submission', 'compute', 'fence'))))
SAMPLE_CHECKERS = (
    'scripts/owner_resource_contract.py', 'scripts/compute_owner_protocol.py',
    'scripts/compute_owner_oracle.py',
    'scripts/qualify_native_sample_owner.py', 'scripts/native_sample_compiler_inputs.py',
    'scripts/native_sample_owner_protocol.py', 'scripts/native_sample_owner_controller.py',
    'scripts/native_sample_owner_oracle.py', 'scripts/native_sample_gny2_oracle.py',
    'scripts/native_sample_owner_recipe.py', 'scripts/native_vertex_fetch_oracle.py',
    'docs/abi/native-layered-graphics-v2.json', 'scripts/owner_process_lifetime.py',
    'scripts/test_native_sample_submit_bridge.py',
    'scripts/test_native_submit.py', 'scripts/test_native_mmio_capture.py',
    'scripts/test_native_sample_essl.py', 'scripts/native_fs_cpu_oracle.py',
    'userspace/gallium/opengpu_native_fs_emit.c', 'userspace/gallium/opengpu_native_fs_emit.h',
    'userspace/gallium/opengpu_native_uniform_emit.c', 'userspace/gallium/opengpu_native_uniform_emit.h',
    'userspace/gallium/opengpu_native_tess_uniform_emit.h', 'userspace/gallium/opengpu_native_texture_tgsi.h',
    'userspace/gallium/opengpu_buffer_tgsi.h',
    'userspace/gallium/opengpu_native_fragment_emit_internal.h',
    'userspace/gallium/opengpu_native_fragment_v2.c', 'userspace/gallium/opengpu_native_fragment_v2.h',
    'userspace/gallium/opengpu_native_fragment_reflection_v2.h',
    'userspace/tests/native_fragment_reflection_v2.h',
    'userspace/tests/fs_glsl_frontend.cpp', 'userspace/tests/fs_glsl_frontend.h',
    'userspace/tests/native_fs_compile.c',
    *(f'userspace/tests/native_sample_essl/{name}.frag' for name in
      ('sample', 'mask-depth', 'mask-depth-keep', 'mrt', 'varying', 'signedness', 'truncation',
       'sample-qualifier', 'alpha-to-coverage', 'explicit-interpolation')))
# These generated includes are fully determined by the registered fixture
# generators and original production bodies below. No missing arbitrary include
# or required consumer is silently ignored.
SAMPLE_GENERATED_INCLUDES = frozenset((
    'native_sample_expected_profile.inc', 'snapshot_submission_under_test.inc',
    'native_enqueue_under_test.inc', 'native_scheduler_under_test.inc',
    'native_admission_under_test.inc', 'native_submit_under_test.inc',
    *(f'native_mmio_{name}_under_test.inc' for name in
      ('fault', 'fence', 'fault_record', 'job_id', 'complete', 'reset_request', 'reset_notify', 'context_reset',
       'abort', 'timeout', 'sched_timeout', 'reset_pending', 'result_error',
       'drain', 'irq', 'enable_irqs', 'quiesce', 'kick', 'set_satp', 'activate_locked',
       'busy', 'wait_idle', 'activate', 'enable', 'flush', 'flush_asid', 'disable',
        'submit', 'invalidate', 'joint_scope', 'joint_profile', 'joint_submit',
        'joint_geometry_profile', 'joint_geometry_submit', 'feedback_submit', 'binned_feedback'))))
SAMPLE_PRODUCER_ROOTS = (
    'scripts/native_sample_live_producer.c', 'scripts/native_sample_submit_producer.c',
    'driver/opengpu_native_frame.c', 'driver/opengpu_native_frame_internal.h',
    'userspace/opengpu_native_sample_graphics.c', 'userspace/opengpu_native_sample_graphics.h',
    'driver/opengpu_hw.c', 'driver/opengpu_device.h', 'driver/opengpu_compute.c',
    'driver/opengpu_scheduler.c', 'driver/opengpu_admission.c', 'driver/opengpu_native_submit.c')
GRAPHICS_CHECKERS = (
    'scripts/qualify_native_sample_graphics_owner.py', 'scripts/native_sample_graphics_inputs.py',
    'scripts/native_sample_graphics_controller.py', 'scripts/native_sample_graphics_protocol.py',
    'scripts/native_sample_graphics_owner_oracle.py', 'scripts/native_sample_graphics_recipe.py',
    'scripts/native_sample_graphics_source_oracle.py', 'scripts/native_sample_graphics_gny2_oracle.py',
    'scripts/test_gallium_compute_uniforms.py', 'scripts/test_gallium_sample_graphics_uniforms.py',
    'scripts/test_gallium_graphics_uniforms.py', 'scripts/apply_mesa_uniform_index_patch.py',
    'scripts/patches/mesa-22.3.6-checked-uniform-index.patch',
    'userspace/tests/native_sample_essl/sample-qualifier.vert',
    'userspace/tests/native_sample_essl/minimum-sample-rate.frag',
    'docs/abi/native-layered-graphics-v2.json', 'docs/abi/native-binned-graphics-v1.json',
    'docs/abi/typed-fragment-state-v1.json')
INTERPOLATION_CHECKERS = (
    'scripts/native_sample_minimum_rate.py', 'scripts/test_native_five.py',
    'scripts/native_joint_geometry_live_bridge.h', 'scripts/native_joint_geometry_live_kernel.c',
    'scripts/apply_mesa_gles_uniform_patch.py', 'scripts/patches/mesa-22.3.6-gles-default-uniforms.patch',
    'scripts/patches/mesa-22.3.6-public-uniform-blocks.patch',
    'scripts/patches/mesa-22.3.6-sample-shading-version.patch',
    'scripts/patches/mesa-22.3.6-sample-shading-context.patch',
    'scripts/patches/mesa-22.3.6-es-sample-interpolation.patch',
    'scripts/patches/mesa-22.3.6-occlusion-query-capability.patch',
    'scripts/patches/mesa-22.3.6-occlusion-query-retirement.patch',
    'scripts/patches/mesa-22.3.6-shared-binding.patch',
    'scripts/patches/mesa-22.3.6-clipped-readback.patch',
    'scripts/patches/mesa-22.3.6-compute-diagnostic.patch',
    'scripts/patches/mesa-22.3.6-patch-diagnostic.patch',
    'scripts/patches/mesa-22.3.6-separable-patch-stages.patch',
    'scripts/patches/mesa-22.3.6-separable-geometry-outputs.patch',
    'scripts/patches/mesa-22.3.6-object-label.patch',
    'scripts/patches/mesa-22.3.6-lost-dispatch.patch',
    'scripts/patches/mesa-22.3.6-glthread-reset.patch',
    'scripts/patches/mesa-22.3.6-reset-status-poll.patch',
    'scripts/patches/mesa-22.3.6-legacy-robust-context.patch',
    'scripts/patches/mesa-22.3.6-robust-context.patch',
    'scripts/patches/mesa-22.3.6-reset-notification.patch',
    'scripts/patches/mesa-22.3.6-es-stage-storage-queries.patch',
    'scripts/patches/mesa-22.3.6-texture-bind-target.patch',
    'scripts/patches/mesa-22.3.6-es-texture-formats.patch',
    'scripts/patches/mesa-22.3.6-depth-cube-capability.patch',
    'scripts/patches/mesa-22.3.6-es-vertex-feedback.patch',
    'scripts/patches/mesa-22.3.6-es-vertex-attrib-format.patch',
    'scripts/patches/mesa-22.3.6-es-gpu-shader5.patch',
    'scripts/patches/mesa-22.3.6-es-cube-array.patch',
    'scripts/patches/mesa-22.3.6-es-geometry-shader.patch',
    'scripts/patches/mesa-22.3.6-es-tessellation-shader.patch',
    'scripts/patches/mesa-22.3.6-es32-version-gates.patch',
    'scripts/patches/mesa-22.3.6-tessellation-limits.patch',
    'scripts/patches/mesa-22.3.6-es32-discovery.patch',
    'scripts/patches/mesa-22.3.6-es32-stage-limits.patch',
    'scripts/patches/mesa-22.3.6-es32-image-size.patch',
    'scripts/patches/mesa-22.3.6-es32-combined-outputs.patch',
    'scripts/patches/mesa-22.3.6-joint-capacity.patch',
    'scripts/patches/mesa-22.3.6-joint-texture-units.patch',
    'scripts/patches/mesa-22.3.6-default-es32.patch',
    'scripts/patches/mesa-22.3.6-es-ubo-alignment.patch',
    'scripts/patches/mesa-22.3.6-es-extension-gates.patch',
    'scripts/patches/mesa-22.3.6-es-default-uniform-limits.patch',
    'scripts/patches/mesa-22.3.6-es-varying-limits.patch',
    'scripts/patches/mesa-22.3.6-es-framebuffer-limits.patch',
    'scripts/patches/mesa-22.3.6-joint-stage.patch',
    'scripts/patches/mesa-22.3.6-cso-joint-stage.patch',
    'scripts/patches/mesa-22.3.6-es32-combined-storage.patch',
    'scripts/patches/mesa-22.3.6-combined-output-link.patch',
    'scripts/patches/mesa-22.3.6-stage-link-limits.patch',
    'scripts/patches/mesa-22.3.6-cso-geometry-tessellation.patch',
    'scripts/patches/mesa-22.3.6-cso-stage-callbacks.patch',
    'userspace/tests/cs_callback_flow.c', 'userspace/tests/native_joint_geometry_mesa_flow.c',
    'userspace/tests/native_sample_essl/sample-qualifier-locations.vert',
    'userspace/tests/native_sample_essl/sample-qualifier-locations.frag',
    'userspace/tests/native_gl_vertex_resources.inc', 'userspace/tests/native_gl_uniform_blocks.inc',
    'userspace/tests/native_gl_vertex_fetch.inc', 'userspace/tests/native_gl_texture_builtins.inc',
    'userspace/tests/native_gl_fragment_buffers.inc', 'userspace/tests/native_gl_fragment_images.inc',
    'scripts/native_fragment_buffer_oracle.py', 'scripts/native_public_geometry_oracle.py',
    'scripts/native_joint_geometry_live_oracle.py', 'scripts/native_joint_geometry_mesa_oracle.py',
    'userspace/tests/native_gl_instancing.inc', 'userspace/tests/native_gl_multisample.inc',
    'userspace/tests/native_gl_typed_mrt.inc', 'userspace/tests/native_gl_debug.inc',
    'userspace/tests/native_sample_essl/extended-multiply.vert', 'userspace/tests/native_sample_essl/typed-rgb.frag',
    'userspace/tests/native_gl_visibility.inc')
BLIT_CHECKERS = (
    'scripts/qualify_framebuffer_blit_sample_host.py', 'scripts/qualify_framebuffer_blit_host.py',
    'scripts/framebuffer_blit_fixture.py', 'scripts/owner_process_lifetime.py',
    'scripts/test_gallium_compute.py', 'userspace/tests/framebuffer_blit_callback.c',
    'userspace/gallium/opengpu_context.c', 'userspace/pipe_opengpu.c',
    'userspace/opengpu_framebuffer_blit.h', 'driver/opengpu_shader_validator.h')
# These are the actual GPU translation units compiled by the Mesa graphics
# builder, plus the production bodies used by its generated Linux includes.
GRAPHICS_PRODUCER_ROOTS = (
    'userspace/tests/graphics_sample_flow.c', 'userspace/tests/graphics_sample_kernel.c',
    'userspace/tests/graphics_sample_owner_ipc.c', 'userspace/tests/native_graphics_uniform_source.c',
    'userspace/tests/graphics_uniform_frontend.cpp',
    'userspace/gallium/opengpu_context.c', 'userspace/gallium/opengpu_screen.c',
    'userspace/gallium/opengpu_cs_emit.c', 'userspace/gallium/opengpu_fs_emit.c',
    'userspace/gallium/opengpu_vs_emit.c', 'userspace/pipe_opengpu.c', 'userspace/opengpu.c',
    'userspace/gallium/opengpu_native_uniform_emit.c', 'userspace/gallium/opengpu_native_fragment_v2.c',
    'userspace/gallium/opengpu_native_graphics.c',
    'userspace/gallium/opengpu_native_graphics_v2.c', 'userspace/gallium/opengpu_native_draw_v2.c',
    'userspace/gallium/opengpu_native_draw.c', 'userspace/opengpu_native_runtime.c',
    'userspace/gallium/opengpu_native_sample_program.c',
    'userspace/gallium/opengpu_native_fs_emit.c',
    *SAMPLE_PRODUCER_ROOTS)
# Explicit external Mesa headers, not a wildcard exemption for missing GPU
# quoted includes. Actual Mesa headers/objects must be bound separately by a
# execution qualifier; this record qualifies the GPU checkout and executor.
GRAPHICS_MESA_INCLUDES = frozenset((
    'compiler/glsl/gl_nir.h', 'compiler/glsl/gl_nir_linker.h',
    'compiler/glsl/glsl_to_nir.h', 'compiler/glsl/ir.h', 'compiler/glsl/standalone.h', 'compiler/nir/nir.h',
    'compiler/nir/nir_builder.h',
    'compiler/shader_enums.h', 'compiler/glsl_types.h', 'util/macros.h',
    'frontend/winsys_handle.h', 'main/mtypes.h', 'nir/nir_to_tgsi.h',
    'pipe/p_context.h', 'pipe/p_defines.h', 'pipe/p_format.h', 'pipe/p_screen.h',
    'pipe/p_shader_tokens.h', 'pipe/p_state.h',
    'program/prog_parameter.h', 'state_tracker/st_atom.h', 'state_tracker/st_context.h', 'state_tracker/st_extensions.h',
    'state_tracker/st_sampler_view.h', 'state_tracker/st_texture.h', 'util/bitscan.h', 'util/format/u_format.h',
    'tgsi/tgsi_build.h', 'tgsi/tgsi_dump.h', 'tgsi/tgsi_parse.h', 'tgsi/tgsi_text.h', 'tgsi/tgsi_ureg.h',
    'util/ralloc.h', 'util/u_debug.h', 'util/u_debug_cb.h', 'util/u_inlines.h', 'util/u_memory.h', 'util/u_pack_color.h', 'util/u_surface.h',
    'util/u_transfer.h', 'util/u_upload_mgr.h'))


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def profile_contract(profile, kind):
    require(kind in KINDS, 'unknown owner executor kind')
    if profile in (SAMPLE_COVERAGE_PROFILE, SAMPLE_INTERPOLATION_PROFILE, SAMPLE_RASTER_MASK_PROFILE,
                   SAMPLE_PIXEL_MASK_PROFILE, SAMPLE_CENTER_COVERAGE_PROFILE):
        require(kind == 'native-sample', profile + ' requires the native sample probe')
        return dict(profile=profile, ownerResourceVersion=2,
                    ownerResourceStage=NATIVE_SAMPLE_FACTORY_CONTRACTS[profile][0], fullResourceQualification=False)
    if profile == TESSELLATION_UNIFORM_PROFILE:
        require(kind == 'native-sample', 'checked tessellation uniforms require the native sample probe')
        return dict(profile=profile, ownerResourceVersion=2, ownerResourceStage=TESSELLATION_UNIFORM_STAGE,
                    fullResourceQualification=False)
    require((profile == IMAGE_FLOAT_PROFILE if kind == INDIRECT_KIND else
             profile in SAMPLE_FACTORY_CONTRACTS if kind in SAMPLE_FACTORY_KINDS else
             profile == owner.PROFILE or ((profile == COMPUTE_STAGE or profile in FULL_COMPUTE_CONTRACTS) and kind == 'compute')),
            'unsupported factory for the selected owner executor kind')
    fields = dict(profile=profile)
    if profile == COMPUTE_STAGE:
        fields.update(ownerResourceVersion=2, ownerResourceStage='compute', fullResourceQualification=False)
    elif profile in FULL_COMPUTE_CONTRACTS:
        fields.update(ownerResourceVersion=2, ownerResourceStage=FULL_COMPUTE_CONTRACTS[profile][0], fullResourceQualification=False)
    return fields


def driver_files(kind, profile=owner.PROFILE):
    require(kind in KINDS, 'unknown owner executor kind')
    profile_contract(profile, kind)
    if kind == INDIRECT_KIND:
        return ['scripts/compute_indirect_owner_driver.cpp', 'scripts/compute_owner_driver.cpp',
                'scripts/compute_owner_capture.hpp', 'scripts/compute_owner_reset.hpp',
                'scripts/compute_storage_atomic_delay.hpp',
                'scripts/compute_storage_recovery.hpp', 'scripts/compute_storage_publication.hpp',
                'scripts/compute_storage_publication_cache.hpp', 'scripts/compute_image_publication.hpp',
                'scripts/compute_image_publication_cache.hpp', 'scripts/compute_texture_publication.hpp',
                'scripts/compute_texture_publication_cache.hpp',
                'scripts/compute_counter_publication.hpp',
                'scripts/compute_counter_publication_cache.hpp',
                'scripts/compute_shared_publication.hpp',
                'scripts/compute_shared_publication_cache.hpp', 'scripts/compute_dma_publication.hpp', 'scripts/compute_dma_publication_cache.hpp',
                'scripts/compute_l1_publication.hpp', 'scripts/compute_l1_publication_cache.hpp', 'scripts/compute_global_recovery.hpp',
                'scripts/compute_cache_alias_observer.hpp',
                'scripts/compute_cache_alias_recovery.hpp', 'scripts/compute_reservation_wait.hpp',
                'scripts/compute_reservation_idle.hpp',
                'scripts/compute_indirect_capture.hpp', 'scripts/compute_owner_phase.hpp',
                'driver/opengpu_kernarg_va.h', *SHARED]
    if kind == BLIT_KIND:
        return ([f'scripts/image_float_framebuffer_blit_sample_owner_driver.cpp'] if profile==IMAGE_FLOAT_PROFILE else []) + ['scripts/native_framebuffer_blit_sample_driver.cpp',
                'scripts/native_framebuffer_blit_driver.cpp',
                'scripts/native_framebuffer_blit_lease.hpp', 'scripts/native_framebuffer_blit_input.hpp',
                'scripts/native_framebuffer_blit_simulation.hpp', 'scripts/attachment_publication.hpp',
                'driver/opengpu_storage_command_abi.h',
                'scripts/native_sample_owner_runtime.hpp', 'scripts/native_sample_owner_capture.hpp', *SHARED]
    if kind == 'native-sample-graphics':
        return (['scripts/image_float_native_sample_graphics_owner_driver.cpp'] if profile==IMAGE_FLOAT_PROFILE else []) + ['scripts/native_sample_graphics_driver.cpp', 'scripts/native_sample_graphics_runtime.hpp',
                'scripts/native_sample_owner_runtime.hpp', 'scripts/native_sample_owner_capture.hpp', *SHARED]
    if kind == 'native-sample':
        float_probe = profile in (IMAGE_FLOAT_PROFILE, TESSELLATION_UNIFORM_PROFILE)
        geometry = ['scripts/image_float_native_sample_owner_driver.cpp', 'scripts/native_geometry_feedback_runtime.hpp']
        sample_wrapper = {SAMPLE_COVERAGE_PROFILE: 'sample_coverage', SAMPLE_INTERPOLATION_PROFILE: 'sample_interpolation',
                          SAMPLE_RASTER_MASK_PROFILE: 'sample_raster_mask',
                          SAMPLE_PIXEL_MASK_PROFILE: 'sample_pixel_mask',
                          SAMPLE_CENTER_COVERAGE_PROFILE: 'sample_center_coverage'}.get(profile)
        wrapper = [f'scripts/{sample_wrapper}_native_sample_owner_driver.cpp'] if sample_wrapper else []
        return (geometry if float_probe else wrapper) + [
            'scripts/native_sample_owner_driver.cpp', 'scripts/native_sample_owner_runtime.hpp',
            'scripts/native_sample_owner_capture.hpp', *SHARED]
    if kind == 'native':
        return ['scripts/native_owner_driver.cpp', 'scripts/native_sample_owner_runtime.hpp',
                'scripts/native_sample_visibility_runtime.hpp', 'scripts/native_sample_owner_capture.hpp',
                'driver/opengpu_visibility_query_abi.h', *SHARED]
    if profile == COMPUTE_STAGE or profile in FULL_COMPUTE_CONTRACTS:
        wrapper = {COMPUTE_STAGE: 'compute_stage', FULL_PROFILE: 'geometry_compute',
                   SAMPLE_PROFILE: 'geometry_compute_sample', IMAGE_FLOAT_PROFILE: 'image_float'}[profile]
        return [f'scripts/{wrapper}_owner_driver.cpp', 'scripts/compute_owner_driver.cpp',
                *SHARED, 'scripts/compute_owner_capture.hpp', 'scripts/compute_owner_reset.hpp',
                'scripts/compute_storage_atomic_delay.hpp', 'scripts/compute_storage_recovery.hpp',
                'scripts/compute_storage_publication.hpp', 'scripts/compute_storage_publication_cache.hpp',
                'scripts/compute_image_publication.hpp', 'scripts/compute_image_publication_cache.hpp',
                'scripts/compute_texture_publication.hpp', 'scripts/compute_texture_publication_cache.hpp',
                'scripts/compute_counter_publication.hpp', 'scripts/compute_counter_publication_cache.hpp',
                'scripts/compute_shared_publication.hpp', 'scripts/compute_shared_publication_cache.hpp', 'scripts/compute_dma_publication.hpp', 'scripts/compute_dma_publication_cache.hpp',
                'scripts/compute_l1_publication.hpp', 'scripts/compute_l1_publication_cache.hpp',
                'scripts/compute_global_recovery.hpp',
                'scripts/compute_cache_alias_observer.hpp', 'scripts/compute_cache_alias_recovery.hpp',
                'scripts/compute_reservation_wait.hpp', 'scripts/compute_reservation_idle.hpp']
    return ([f'scripts/{kind}_owner_driver.cpp', *SHARED] +
            (['scripts/compute_owner_capture.hpp', 'scripts/compute_owner_reset.hpp',
              'scripts/compute_storage_atomic_delay.hpp', 'scripts/compute_storage_recovery.hpp',
              'scripts/compute_storage_publication.hpp', 'scripts/compute_storage_publication_cache.hpp',
              'scripts/compute_image_publication.hpp', 'scripts/compute_image_publication_cache.hpp',
              'scripts/compute_texture_publication.hpp', 'scripts/compute_texture_publication_cache.hpp',
              'scripts/compute_counter_publication.hpp', 'scripts/compute_counter_publication_cache.hpp',
                'scripts/compute_shared_publication.hpp', 'scripts/compute_shared_publication_cache.hpp', 'scripts/compute_dma_publication.hpp', 'scripts/compute_dma_publication_cache.hpp',
                'scripts/compute_l1_publication.hpp', 'scripts/compute_l1_publication_cache.hpp',
              'scripts/compute_global_recovery.hpp',
              'scripts/compute_cache_alias_observer.hpp', 'scripts/compute_cache_alias_recovery.hpp',
              'scripts/compute_reservation_wait.hpp', 'scripts/compute_reservation_idle.hpp'] if kind == 'compute' else []))


def sample_fixture_macros(path, source):
    """Resolve only the registered fixture's unmodified local default.

    This is not a C preprocessor: overrides used by mutation tests cannot
    qualify a producer. Both producer scanners still bind the real C body's
    complete include closure after resolving this one exact form.
    """
    macro = b'OPENGPU_PROTECTED_TESS_SOURCE'
    uses = re.findall(rb'\b' + macro + rb'\b', source)
    if not uses:
        return {}
    default = (b'#ifndef ' + macro + b'\n#define ' + macro +
               b' "../opengpu_protected_tessellation.c"\n#endif\n#include ' + macro)
    fixture = ROOT / 'driver/tests/opengpu_native_submit_fixture.c'
    target = ROOT / 'driver/opengpu_protected_tessellation.c'
    require(path == fixture and source.count(default) == 1 and
            len(uses) == 3,
            'unsupported native sample fixture macro include')
    require(target.is_file() and target.resolve() == target,
            'missing/aliased protected tessellation producer source')
    return {macro: b'"../opengpu_protected_tessellation.c"'}


def sample_producer_files():
    """Bind actual C producer/include closure and extracted production bodies."""
    search = [ROOT / name for name in ('driver', 'driver/tests',
        'driver/tests/private_snapshot_stubs', 'driver/tests/mmu_stubs',
        'driver/tests/compute_submit_stubs')]
    pending, observed = [ROOT / name for name in SAMPLE_PRODUCER_ROOTS], set()
    while pending:
        path = pending.pop().resolve(strict=True)
        require(path.is_relative_to(ROOT), 'native sample source escapes its checkout')
        if path in observed:
            continue
        observed.add(path)
        source = path.read_bytes()
        macros = sample_fixture_macros(path, source)
        for match in builder.INCLUDE.finditer(source):
            directive = re.sub(rb'^[ \t]*#[ \t]*include[ \t]*', b'', match[0]).strip()
            directive = directive.split(b'//', 1)[0].strip()
            directive = macros.get(directive, directive)
            parsed = re.fullmatch(rb'([<"])([^>"]+)[>"]', directive)
            require(parsed is not None, 'unsupported native sample producer include')
            name = os.fsdecode(parsed[2])
            candidates = ([path.parent] if parsed[1] == b'"' else []) + search
            actual = next(((directory / name).resolve() for directory in candidates
                           if (directory / name).is_file()), None)
            if actual is not None:
                pending.append(actual)
            elif parsed[1] == b'"':
                require(name in SAMPLE_GENERATED_INCLUDES,
                        'missing native sample producer dependency: ' + name)
    return tuple(sorted(str(path.relative_to(ROOT)) for path in observed))


def graphics_producer_files(roots=None, generated=None):
    """Conservatively bind all GPU include candidates in actual build paths.

    The flow and kernel units use different include-path orders. Recording
    their union also binds conditional includes and every possible local
    shadow; only explicitly named generated bodies and Mesa headers may be
    absent. Generated bodies are bound through their original production
    files and the mandatory extraction scripts in SAMPLE_CHECKERS.
    """
    search = [ROOT / name for name in ('userspace/tests', 'userspace/gallium', 'userspace',
        'driver', 'driver/tests', 'driver/tests/private_snapshot_stubs',
        'driver/tests/mmu_stubs', 'driver/tests/compute_submit_stubs')]
    pending, observed = [ROOT / name for name in (GRAPHICS_PRODUCER_ROOTS if roots is None else roots)], set()
    generated = SAMPLE_GENERATED_INCLUDES if generated is None else generated
    while pending:
        path = pending.pop()
        require(path.is_file(), 'missing native sample graphics producer: ' + str(path))
        require(path.resolve(strict=True) == path and path.is_relative_to(ROOT),
                'aliased native sample graphics producer: ' + str(path))
        if path in observed:
            continue
        observed.add(path)
        source = path.read_bytes()
        macros = sample_fixture_macros(path, source)
        for match in builder.INCLUDE.finditer(source):
            directive = re.sub(rb'^[ \t]*#[ \t]*include[ \t]*', b'', match[0]).strip()
            directive = directive.split(b'//', 1)[0].strip()
            directive = re.sub(rb'/\*.*?\*/', b'', directive).strip()
            directive = macros.get(directive, directive)
            parsed = re.fullmatch(rb'([<"])([^>"]+)[>"]', directive)
            require(parsed is not None,
                    'unsupported native sample graphics producer include in ' + str(path) + ': ' + repr(directive))
            name = os.fsdecode(parsed[2])
            require(not Path(name).is_absolute(),
                    'escaping native sample graphics include: ' + name)
            candidates = ([path.parent] if parsed[1] == b'"' else []) + search
            actual = {Path(os.path.abspath(directory / name)) for directory in candidates
                      if (directory / name).exists() or (directory / name).is_symlink()}
            if actual:
                pending.extend(actual)
            elif parsed[1] == b'"':
                require(name in generated or name in GRAPHICS_MESA_INCLUDES,
                        'missing native sample graphics producer dependency: ' + name)
    return tuple(sorted(str(path.relative_to(ROOT)) for path in observed))


def checker_files(kind, profile=None):
    require(kind in KINDS, 'unknown owner executor kind')
    if kind == BLIT_KIND:
        for name in BLIT_CHECKERS:
            path = ROOT / name
            require(path.is_file() and path.resolve() == path, 'missing/aliased required blit checker: '+name)
        return tuple(dict.fromkeys((*CHECKERS, *BLIT_CHECKERS)))
    if kind in ('compute', INDIRECT_KIND):
        mandatory = (*COMPUTE_CHECKERS, 'scripts/compute_indirect_sources.py',
                     *(INDIRECT_CHECKERS if kind == INDIRECT_KIND else ()))
        for name in (*CHECKERS, *mandatory):
            path = ROOT / name
            require(path.is_file() and path.resolve() == path, 'missing/aliased compute checker: ' + name)
        roots = (*COMPUTE_PRODUCER_ROOTS, *(
            ('userspace/tests/compute_indirect_frontend.c',) if kind == INDIRECT_KIND else ()))
        return tuple(dict.fromkeys((*CHECKERS, *mandatory,
            *graphics_producer_files(roots, COMPUTE_GENERATED_INCLUDES))))
    if kind not in SAMPLE_KINDS:
        return CHECKERS
    # Every fixed consumer is mandatory even before it has a valid build. A
    # partially integrated checkout cannot qualify by omitting absent files.
    interpolation = kind == 'native-sample' and profile in (
        SAMPLE_INTERPOLATION_PROFILE, SAMPLE_RASTER_MASK_PROFILE, SAMPLE_PIXEL_MASK_PROFILE,
        SAMPLE_CENTER_COVERAGE_PROFILE)
    graphics = kind == 'native-sample-graphics' or interpolation
    mandatory = (*SAMPLE_CHECKERS, *(GRAPHICS_CHECKERS if graphics else ()),
                 *(INTERPOLATION_CHECKERS if interpolation else ()))
    if kind == 'native-sample' and profile in (SAMPLE_RASTER_MASK_PROFILE, SAMPLE_PIXEL_MASK_PROFILE,
                                              SAMPLE_CENTER_COVERAGE_PROFILE):
        mandatory += ('userspace/tests/native_sample_essl/raster-sample-mask.frag',)
    if kind == 'native-sample' and profile in (SAMPLE_PIXEL_MASK_PROFILE, SAMPLE_CENTER_COVERAGE_PROFILE):
        mandatory += ('userspace/tests/native_sample_essl/pixel-sample-output.frag',
                      'userspace/tests/native_sample_essl/discard-depth.frag')
    for name in mandatory:
        path = ROOT / name
        require(path.is_file(), 'missing required native sample checker: ' + name)
        require(path.resolve() == path, 'aliased native sample checker source: ' + name)
    producer = graphics_producer_files if graphics else sample_producer_files
    return tuple(dict.fromkeys((*CHECKERS, *mandatory, *producer())))


def build_lock_paths(directory, kind):
    require(kind in KINDS, 'unknown owner executor kind')
    paths = [directory / '.lock']  # Existing common shard cache stays serialized.
    if kind in SAMPLE_FACTORY_KINDS:
        target = directory / 'executors' / kind
        require(target.resolve() == target, 'native sample executor lock must not be aliased')
        target.mkdir(parents=True, exist_ok=True)
        paths.append(target / '.lock')
        require(all(not path.is_symlink() for path in paths), 'native sample build lock must not be aliased')
    return tuple(paths)


def hashes(names):
    return {name: common.sha(ROOT / name) for name in names}


def inside(path):
    path = Path(path).resolve(strict=True)
    require(path.is_relative_to(ROOT / '.artifacts'), 'owner executor paths must be inside this checkout .artifacts')
    return path


def compiler_identity(path):
    path = Path(path).resolve(strict=True)
    return dict(path=str(path), sha256=common.sha(path),
                version=subprocess.check_output([str(path), '--version'], text=True))


def model_identity(directory, flashsim, shards, *, reshard_dir=None, reshard_tool=None):
    require(type(shards) is int and shards > 0, 'invalid owner shard count')
    prepared = owner.prepared(directory)
    # prepared() binds this strict factory manifest to the emitted RTL and all
    # source hashes. Never choose an executor from a requested record label.
    manifest_bytes = (directory / 'owner-manifest.json').read_bytes()
    require(hashlib.sha256(manifest_bytes).hexdigest() == prepared['manifest_sha256'],
            'owner factory changed after prepared RTL validation')
    manifest = json.loads(manifest_bytes)
    generated = flash.generated_sources(directory / 'flashsim-dut', shards)
    record = json.loads((directory / 'flashsim-dut/generation.json').read_text())
    generator = flash.generator_inputs(flashsim)
    require(record.get('context') == dict(generator=generator, rtl_sha256=prepared['rtl_sha256']) and
            record.get('generated') == generated and
            record.get('mlir_sha256') == common.sha(directory / 'flashsim-dut/hw.mlir'),
            'owner generation does not match the complete prepared RTL, assertions or toolchain')
    model = dict(profile=manifest['profile'], dut_directory=str(directory / 'flashsim-dut'),
                preparation_sha256=common.sha(directory / 'preparation.json'),
                profile_manifest_sha256=prepared['manifest_sha256'],
                generation_sha256=common.sha(directory / 'flashsim-dut/generation.json'),
                rtl_sha256=prepared['rtl_sha256'], generated=generated, generator=generator)
    require((reshard_dir is None) == (reshard_tool is None),
            'owner reshard directory and tool must be supplied together')
    if reshard_dir is not None:
        derived = inside(reshard_dir)
        require(derived == Path(reshard_dir).absolute(), 'owner reshard directory must not be aliased')
        tool = Path(reshard_tool).resolve(strict=True)
        runner = flash.Runner(directory, True, flashsim, shards=shards,
                              reshard=derived, reshard_tool=tool, two_cu_vga=True)
        reshard = runner.checked_reshard(generated)
        model.update(dut_directory=str(derived), generated=reshard.pop('derived'),
                     reshard=dict(tool=str(tool), **reshard))
    return model


def checked_builder(record, model, kind, options, compiler, *, compiled_dut=None):
    files = driver_files(kind, model['profile'])
    if kind in SAMPLE_FACTORY_KINDS:
        builder.validate_driver_includes([ROOT / name for name in
            [files[0], *DEFAULT_DEPENDENCIES, *files[1:]]],
            Path(model['dut_directory']) / 'dut.h', Path(model['dut_directory']))
    require(type(options) is dict and set(options) == {'shard_opt', 'commit_opt',
            'conservative_alias', 'strict_flex_arrays', 'precompiled_header'} and
            options['shard_opt'] in ('-O0', '-O1', '-O2', '-O3') and options['commit_opt'] == '-O0' and
            options['strict_flex_arrays'] is False and
            all(type(options[k]) is bool for k in ('conservative_alias', 'precompiled_header')),
            'incomplete or unsupported owner executor build options')
    expected_inputs = {str((ROOT / name).resolve()): digest for name, digest in
                       hashes([files[0], *DEFAULT_DEPENDENCIES, *files[1:]]).items()}
    require(record.get('dut_header_sha256') == model['generated']['files']['dut.h'] and
            record.get('dut_sources') == {n: h for n, h in model['generated']['files'].items() if n != 'dut.h'} and
            record.get('driver_source') == str((ROOT / files[0]).resolve()) and
            record.get('driver_inputs') == expected_inputs and
            str(Path(record['compiler']).resolve()) == compiler['path'] and
            record.get('compiler_version') == compiler['version'] and
            record.get('environment') == {k: os.environ.get(k, '') for k in builder.ENVIRONMENT},
            'owner executor builder does not match the model, driver dependencies or compiler')
    for name, expected in options.items():
        require(type(record.get(name)) is type(expected) and record[name] == expected,
                'owner executor compiler options differ: ' + name)
    flags = ['c++', '-std=gnu++17', '-fPIC', '-fPIE', '-w']
    if 'clang' in compiler['version'].lower():
        flags += ['-Wno-parentheses-equality', '-fbracket-depth=4096']
    flags += ['-I', compiled_dut or model['dut_directory']]
    driver_flags = flags[:-2] + ['-I', str(ROOT / 'scripts/flashsim_native'),
                                '-I', str(ROOT / 'scripts'), *flags[-2:], '-O1']
    require(record.get('base_flags') == flags and record.get('driver_flags') == driver_flags and
            set(record.get('objects', {})) == {Path(n).stem + '.o' for n in record['dut_sources']} and
            all(type(h) is str and len(h) == 64 and all(c in '0123456789abcdef' for c in h)
                for h in record['objects'].values()),
            'owner executor compile flags or linked shard set differ')


def shared_owner_shards(qualification, model, compiler, options, shards):
    """Pin another successful build of this exact generated DUT."""
    path = Path(qualification).absolute()
    require(path.is_file() and path == path.resolve() and path.name == 'qualification.json'
            and path.parent.parent.name == 'executors', 'invalid shared shard qualification path')
    directory = path.parents[2]
    dut = directory / 'flashsim-dut'
    record = json.loads(path.read_text())
    require(record.get('schema') == 'opengpu-owner-executor-v1' and type(record.get('version')) is int
            and record['version'] == 1
            and record.get('kind') == path.parent.name and record.get('owner_output') == str(directory)
            and record.get('backend', 'flashsim') == 'flashsim'
            and record.get('executorBuildVerified') is True
            and record.get('compiler') == compiler and record.get('options') == options,
            'shared shards require a successful FlashSim build with the same compiler options')
    donor_model = record['model']
    require(all(donor_model.get(key) == value for key, value in model.items()
                if key not in ('dut_directory', 'preparation_sha256', 'generated')),
            'shared shards belong to a different prepared model')
    generation = dut / 'generation.json'
    require(dut.resolve() == dut and not generation.is_symlink()
            and common.sha(generation) == model['generation_sha256']
            and flash.generated_sources(dut, shards) == model['generated'],
            'shared generated sources changed after qualification')
    compiled_model = model
    reshard = donor_model.get('reshard')
    if reshard is not None:
        compiled = Path(donor_model['dut_directory'])
        require(compiled.is_absolute() and compiled == compiled.resolve(strict=True)
                and compiled != dut, 'shared reshard directory is invalid or aliased')
        tool = Path(reshard['tool']).resolve(strict=True)
        runner = flash.Runner(directory, True, Path(record['flashsim']), shards=shards,
                              reshard=compiled, reshard_tool=tool, two_cu_vga=True)
        receipt = runner.checked_reshard(model['generated'])
        compiled_model = {**model, 'dut_directory': str(compiled), 'generated': receipt.pop('derived')}
        require(reshard == dict(tool=str(tool), **receipt)
                and record.get('compiled_dut_directory', str(compiled)) == str(compiled),
                'shared reshard receipt differs from the verified transformation')
        dut = compiled
    else:
        require(donor_model.get('dut_directory') == str(dut)
                and record.get('compiled_dut_directory', str(dut)) == str(dut),
                'shared generated model path differs')
    require(donor_model['generated'] == compiled_model['generated'],
            'shared native object sources differ from the qualified model')
    snapshot = path.parent / 'builder.json'
    require(snapshot.is_file() and not snapshot.is_symlink()
            and record.get('builder_sha256') == common.sha(snapshot), 'shared builder snapshot changed')
    built = json.loads(snapshot.read_text())
    generated = compiled_model['generated']['files']
    sources = {name: digest for name, digest in generated.items() if name != 'dut.h'}
    require(built.get('dut_header_sha256') == generated['dut.h'] and built.get('dut_sources') == sources
            and built.get('base_flags', [])[-2:] == ['-I', str(dut)]
            and str(Path(built['compiler']).resolve()) == compiler['path']
            and built.get('compiler_version') == compiler['version'],
            'shared builder snapshot differs from the generated sources or compiler')
    objects = built.get('objects', {})
    require(type(objects) is dict
            and set(objects) == {Path(name).stem + '.o' for name in sources}
            and all(type(value) is str and re.fullmatch('[0-9a-f]{64}', value) for value in objects.values()),
            'shared builder does not record the complete object set')
    return dut, dict(directory=str(directory / 'flashsim-build'), objects=objects), compiled_model


def verify_qualification(path, *, executor=None, kind='compute', backend=None):
    """Recheck original source/tool/model/build/binary identity; executes no GPU job."""
    require(not Path(path).is_symlink(), 'owner qualification must not be aliased')
    path = inside(path)
    record = json.loads(path.read_text())
    required = dict(schema='opengpu-owner-executor-v1', version=1, kind=kind,
                    executorBuildVerified=True,
                    sourceQualificationRequired=True, gpuExecution=False,
                    clockQualified=False, fpsQualified=False)
    require(all(type(record.get(k)) is type(v) and record[k] == v for k, v in required.items()),
            'owner executor qualification has the wrong kind, schema, profile or scope')
    record_backend = record.get('backend', 'flashsim')
    require(backend is None or record_backend == backend,
            'owner qualification backend differs from the requested backend')
    if record_backend == 'verilator':
        import prepare_owner_verilator_executor as verilator
        return verilator.verify_qualification(path, record, executor=executor, kind=kind)
    require(record_backend == 'flashsim', 'unsupported owner executor backend')
    directory = inside(record['owner_output'])
    recorded_model = record['model']
    reshard = recorded_model.get('reshard')
    model_args = (dict(reshard_dir=recorded_model['dut_directory'], reshard_tool=reshard['tool'])
                  if reshard is not None else {})
    model = model_identity(directory, Path(record['flashsim']), record['shards'], **model_args)
    contract = profile_contract(model['profile'], kind)
    require(all(type(record.get(k)) is type(v) and record[k] == v for k, v in contract.items()),
            'owner executor profile differs from its exact prepared factory')
    if model['profile'] == owner.PROFILE:
        require(not any(k in record for k in ('ownerResourceVersion', 'ownerResourceStage', 'fullResourceQualification')),
                'frozen owner executor cannot carry compute-stage labels')
    files = driver_files(kind, model['profile'])
    require(record.get('source_root') == str(ROOT) and
            path == directory / 'executors' / kind / 'qualification.json',
            'owner qualification was moved or uses another source checkout')
    executable = path.parent / 'executor'
    require(executable.is_file() and not executable.is_symlink() and os.access(executable, os.X_OK),
            'qualified owner executable is missing or aliased')
    if executor is not None:
        require(Path(executor).absolute() == executable and not Path(executor).is_symlink(),
                'controller selected an unqualified owner executable')
    require(record.get('source_sha256') == hashes([*files, *DEFAULT_DEPENDENCIES,
            *checker_files(kind, model['profile'])]),
            'owner executor source or checker changed')
    require(record.get('model') == model, 'owner executor no longer matches the complete model')
    compiler = compiler_identity(record['compiler']['path'])
    require(record['compiler'] == compiler, 'owner executor compiler changed')
    snapshot = path.parent / 'builder.json'
    require(snapshot.is_file() and not snapshot.is_symlink() and
            record.get('builder_sha256') == common.sha(snapshot),
            'owner executor build snapshot changed or is aliased')
    built = json.loads(snapshot.read_text())
    compiled_dut = record.get('compiled_dut_directory', model['dut_directory'])
    require(type(compiled_dut) is str and Path(compiled_dut).is_absolute()
            and '..' not in Path(compiled_dut).parts,
            'invalid recorded compiler model path')
    native_model = model
    donor = record.get('reshard_donor')
    if donor is not None:
        require(reshard is None, 'owner executor cannot combine direct and shared resharding')
        selected, _, native_model = shared_owner_shards(
            donor, model, compiler, record['options'], record['shards'])
        require(str(selected) == compiled_dut and native_model is not model,
                'recorded shared reshard does not match the compiled path')
    elif reshard is not None:
        require(compiled_dut == model['dut_directory'], 'invalid recorded derived model path')
    else:
        require(Path(compiled_dut).name == 'flashsim-dut', 'invalid recorded original model path')
    checked_builder(built, native_model, kind, record['options'], compiler, compiled_dut=compiled_dut)
    require(record.get('executable_sha256') == common.sha(executable) == built.get('executable_sha256'),
            'owner executor binary changed or belongs to another build')
    return record


def probe_executor(path, *, executor=None, kind, backend=None):
    """Run discovery on the qualified executable and validate its hardware observations."""
    from compute_owner_protocol import profile_bytes, strict_json
    from owner_process_lifetime import CleanupIncomplete
    from run_owner_bounded import run_bounded

    require(kind in ('compute', *SAMPLE_KINDS), 'owner executor kind has no discovery probe')
    record = verify_qualification(path, executor=executor, kind=kind, backend=backend)
    binary = inside(path).parent / 'executor'
    with ExitStack() as locks:
        for lock_path in build_lock_paths(inside(record['owner_output']), kind):
            require(not lock_path.is_symlink(), 'owner probe lock must not be aliased')
            lock = locks.enter_context(lock_path.open('a'))
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        require(verify_qualification(path, executor=executor, kind=kind, backend=backend) == record,
                'owner inputs changed before the MMIO probe')
        temporary = Path(tempfile.mkdtemp(prefix='owner-probe-', dir=ROOT / '.artifacts'))
        cleanup_known = True

        def interrupted(signum, _frame):
            raise InterruptedError('owner probe interrupted by signal ' + str(signum))

        previous = {sig: signal.signal(sig, interrupted) for sig in (signal.SIGINT, signal.SIGTERM)}
        try:
            observed = temporary / 'profile.json'
            code = run_bounded([str(binary), '--probe-profile', str(observed)], 8192, 600)
            require(code == 0, 'owner MMIO probe exited with code ' + str(code))
            require(observed.is_file() and not observed.is_symlink(), 'missing or aliased MMIO probe output')
            profile = strict_json(observed)
            if kind == 'compute':
                name = None if record['profile'] == owner.PROFILE else record['profile']
                require(isinstance(profile, dict) and profile.get('ownerProfile') == name,
                        'MMIO probe read another compute owner factory')
                profile_bytes(profile)
            else:
                from native_sample_owner_protocol import profile_bytes as sample_profile_bytes
                # The private TCS/TES configuration keeps the float owner's
                # published MMIO words. The build receipt pins its own RTL.
                public_profile = (IMAGE_FLOAT_PROFILE if record['profile'] == TESSELLATION_UNIFORM_PROFILE
                                  else record['profile'])
                sample_profile_bytes(profile, owner_profile=public_profile)
            require(verify_qualification(path, executor=executor, kind=kind, backend=backend) == record,
                    'owner inputs changed during the MMIO probe')
            print('Actual original probe PASS kind=' + kind + ' words=' + str(len(profile['words'])) +
                  ' registers=' + str(len(profile['registers'])) +
                  ' resetCount=1 gpuExecution=false clockQualified=false fpsQualified=false', flush=True)
        except CleanupIncomplete:
            cleanup_known = False
            print('Consumer exit unproven; preserve probe inputs: ' + str(temporary), file=sys.stderr)
            raise
        finally:
            try:
                if cleanup_known:
                    shutil.rmtree(temporary)
            finally:
                for sig, handler in previous.items():
                    signal.signal(sig, handler)


def build_executor(directory, flashsim, kind, *, shards=32, jobs=1,
                   precompiled_header=False, conservative_alias=False, shard_opt='-O2',
                   reuse_shards_from=None, reshard_dir=None, reshard_tool=None):
    directory = inside(directory)
    require(kind in KINDS and type(jobs) is int and jobs > 0, 'invalid executor kind or compiler jobs')
    require(shard_opt in ('-O0', '-O1', '-O2', '-O3'), 'invalid owner shard optimization')
    require(reuse_shards_from is None or (reshard_dir is None and reshard_tool is None),
            'select direct resharding or a shared shard qualification')
    target = directory / 'executors' / kind
    require(target.resolve() == target, 'owner executor output directory must not be aliased')
    target.mkdir(parents=True, exist_ok=True)
    require(all(not (target / name).is_symlink() for name in ('qualification.json', 'builder.json', 'executor')),
            'owner executor output files must not be aliased')
    path = target / 'qualification.json'
    # A failed fresh attempt cannot leave an earlier success reusable.
    path.unlink(missing_ok=True)
    model_args = (dict(reshard_dir=reshard_dir, reshard_tool=reshard_tool)
                  if reshard_dir is not None or reshard_tool is not None else {})
    model = model_identity(directory, flashsim, shards, **model_args)
    contract = profile_contract(model['profile'], kind)
    files = driver_files(kind, model['profile'])
    if kind == BLIT_KIND:
        # Reject an incomplete/shadowed actual TU before launching the shared
        # builder, then repeat the same closure check on its returned record.
        builder.validate_driver_includes([ROOT / name for name in
            [files[0], *DEFAULT_DEPENDENCIES, *files[1:]]],
            Path(model['dut_directory']) / 'dut.h', Path(model['dut_directory']))
    checkers = checker_files(kind, model['profile'])
    sources = hashes([*files, *DEFAULT_DEPENDENCIES, *checkers])
    compiler_path = shutil.which('c++')
    require(compiler_path, 'owner executor requires c++')
    compiler = compiler_identity(compiler_path)
    options = dict(shard_opt=shard_opt, commit_opt='-O0', conservative_alias=conservative_alias,
                   strict_flex_arrays=False, precompiled_header=precompiled_header)
    # Share only the guarded shard/object cache, not a mutable executor identity.
    build = directory / 'flashsim-build'
    require(build.resolve() == build, 'owner shard cache must not be aliased')
    dut, shard_cache = Path(model['dut_directory']), None
    native_model = model
    if reuse_shards_from is not None:
        dut, shard_cache, native_model = shared_owner_shards(
            reuse_shards_from, model, compiler, options, shards)
        require(dut.parent != directory, 'select a different owner output for shared shards')
    # Compile the new driver with the exact include path used by the shared
    # objects, including path-dependent header expansions in inline code.
    command = [sys.executable, str(ROOT / 'scripts/build_native_flashsim.py'),
               '--dut-dir', str(dut), '--build-dir', str(build),
               '--driver', str(ROOT / files[0]), '--jobs', str(jobs),
               '--cxx', 'c++', '--shard-opt=' + shard_opt]
    for name in files[1:]:
        command += ['--driver-dependency', str(ROOT / name)]
    if precompiled_header:
        command += ['--precompiled-header']
    if conservative_alias:
        command += ['--conservative-alias']
    with tempfile.TemporaryDirectory(prefix='executor-', dir=ROOT / '.artifacts') as temporary:
        if shard_cache is not None:
            cache = Path(temporary) / 'shards.json'
            common.write_json(cache, shard_cache)
            command += ['--shard-cache', str(cache)]
        process = subprocess.Popen(command, cwd=ROOT, start_new_session=True,
            env=dict(os.environ, TMPDIR=temporary, PYTHONDONTWRITEBYTECODE='1'))
        try:
            code = process.wait()
        except BaseException:
            if process.poll() is None:
                os.killpg(process.pid, signal.SIGTERM)
                process.wait()  # The builder handles SIGTERM and joins its compilers.
            raise
        require(code == 0, 'owner executor compilation failed')
    require(model == model_identity(directory, flashsim, shards, **model_args) and
            sources == hashes([*files, *DEFAULT_DEPENDENCIES, *checker_files(kind, model['profile'])]) and
            compiler == compiler_identity(compiler['path']), 'owner inputs changed during executor build')
    snapshot = build / 'native-flashsim-build.json'
    built = json.loads(snapshot.read_text())
    checked_builder(built, native_model, kind, options, compiler, compiled_dut=str(dut))
    executable = build / 'native_product_driver'
    # macOS may retain the code signature of an executable already run from
    # this path. Publish a new inode so each binary has its own signing state.
    with tempfile.TemporaryDirectory(prefix='publish-', dir=target) as publish:
        candidate = Path(publish) / 'executor'
        shutil.copy2(executable, candidate)
        require(built.get('executable_sha256') == common.sha(candidate), 'owner executable differs from builder')
        candidate.replace(target / 'executor')
    shutil.copyfile(snapshot, target / 'builder.json')
    qualification = dict(schema='opengpu-owner-executor-v1', version=1, kind=kind,
        **contract, executorBuildVerified=True, sourceQualificationRequired=True,
        gpuExecution=False, clockQualified=False, fpsQualified=False, source_root=str(ROOT),
        owner_output=str(directory), flashsim=str(flashsim.resolve()), shards=shards,
        source_sha256=sources, model=model, compiler=compiler, options=options,
        builder_sha256=common.sha(target / 'builder.json'), executable_sha256=common.sha(target / 'executor'))
    if shard_cache is not None:
        qualification['compiled_dut_directory'] = str(dut)
        if native_model is not model:
            qualification['reshard_donor'] = str(Path(reuse_shards_from).absolute())
    common.write_json(path, qualification)
    try:
        verify_qualification(path, executor=target / 'executor', kind=kind)
    except BaseException:
        path.unlink(missing_ok=True)
        raise
    return path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--stage', required=True, choices=('build', 'check', 'probe'))
    parser.add_argument('--kind', required=True, choices=KINDS)
    parser.add_argument('--backend', choices=('flashsim', 'verilator'),
                        help='build with this backend or require it when checking or probing a qualification')
    parser.add_argument('--owner-output', type=Path)
    parser.add_argument('--flashsim-dir', type=Path)
    parser.add_argument('--reshard-dir', type=Path, help='verified derived FlashSim DUT sources')
    parser.add_argument('--reshard-tool', type=Path, help='FlashSim checkout that derived the DUT')
    parser.add_argument('--qualification', type=Path)
    parser.add_argument('--executor', type=Path)
    parser.add_argument('--shards', type=int, default=32)
    parser.add_argument('--jobs', type=int, default=1)
    parser.add_argument('--precompiled-header', action='store_true')
    parser.add_argument('--conservative-alias', action='store_true')
    parser.add_argument('--shard-opt', choices=('-O0', '-O1', '-O2', '-O3'), default='-O2')
    parser.add_argument('--reuse-shards-from', type=Path,
                        help='qualification.json for a successful FlashSim build of the identical DUT')
    args = parser.parse_args()
    if args.reuse_shards_from is not None and (args.stage != 'build' or args.backend == 'verilator'):
        parser.error('--reuse-shards-from requires --stage build with FlashSim')
    if (args.reshard_dir is None) != (args.reshard_tool is None):
        parser.error('--reshard-dir and --reshard-tool are required together')
    if args.reshard_dir is not None and (args.stage != 'build' or args.backend == 'verilator'):
        parser.error('DUT resharding applies to a FlashSim build')
    if args.reshard_dir is not None and args.reuse_shards_from is not None:
        parser.error('select --reshard-dir or --reuse-shards-from')
    if args.stage in ('check', 'probe'):
        if args.qualification is None:
            parser.error('--stage ' + args.stage + ' requires --qualification')
        if args.stage == 'probe':
            probe_executor(args.qualification, executor=args.executor, kind=args.kind, backend=args.backend)
        else:
            verify_qualification(args.qualification, executor=args.executor, kind=args.kind, backend=args.backend)
    else:
        backend = args.backend or 'flashsim'
        if args.owner_output is None or (backend == 'flashsim' and args.flashsim_dir is None):
            parser.error('--stage build requires --owner-output and FlashSim also requires --flashsim-dir')
        if backend == 'verilator' and (args.flashsim_dir is not None or args.jobs != 1
                or args.precompiled_header or args.conservative_alias or args.shard_opt != '-O2'):
            parser.error('Verilator executors use the bound native model and one original driver compilation')
        directory = inside(args.owner_output)
        def terminate(_signal, _frame):
            raise KeyboardInterrupt('owner executor build terminated')
        previous = signal.signal(signal.SIGTERM, terminate)
        try:
            with ExitStack() as stack:
                for lock_path in build_lock_paths(directory, args.kind):
                    lock = stack.enter_context(lock_path.open('a'))
                    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                if backend == 'verilator':
                    import prepare_owner_verilator_executor as verilator
                    path = verilator.build_executor(directory, args.kind)
                else:
                    path = build_executor(directory, args.flashsim_dir.resolve(), args.kind,
                        shards=args.shards, jobs=args.jobs, precompiled_header=args.precompiled_header,
                        conservative_alias=args.conservative_alias, shard_opt=args.shard_opt,
                        reuse_shards_from=args.reuse_shards_from,
                        reshard_dir=args.reshard_dir, reshard_tool=args.reshard_tool)
        finally:
            signal.signal(signal.SIGTERM, previous)
        print('OWNER_EXECUTOR_QUALIFICATION ' + str(path), flush=True)
    print('OWNER_EXECUTOR_INPUTS_PASS kind=' + args.kind +
          ' gpuExecution=false clockQualified=false fpsQualified=false', flush=True)


if __name__ == '__main__':
    main()
