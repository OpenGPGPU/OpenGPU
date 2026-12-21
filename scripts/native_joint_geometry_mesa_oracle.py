#!/usr/bin/env python3
"""Independent original indexed PATCHES, RX/GUR graph and MRT4 result checks."""

import functools
from fractions import Fraction
from itertools import product
import math
import operator
import struct

from compute_owner_oracle import verify_continued_memory as verify_geometry_continuation
from compute_owner_protocol import required_flags, uint
from five_stage_frame_oracle import bits
from five_stage_inputs import BINDINGS, FRAME_CLEAR, FRAME_PITCH, NAMES, STAGES, STAGE_SUMS, require
from native_joint_geometry_live_oracle import (
    PATCH_REPLY_FAILURES, READ_FAULT_MODES, RECORDS, VERTEX_READ_FAULT, physical, verify_guards,
)

IMAGE_OFFSET = 64
IMAGE_WIDTH = 4
IMAGE_HEIGHT = 4
IMAGE_BYTES = IMAGE_HEIGHT * FRAME_PITCH
ASTC_FOOTPRINTS = ((4, 4), (5, 4), (5, 5), (6, 5), (6, 6), (8, 5), (8, 6), (8, 8),
                   (10, 5), (10, 6), (10, 8), (10, 10), (12, 10), (12, 12))
COMPRESSED_FORMATS = (*range(54, 64), *range(65, 65 + 2 * len(ASTC_FOOTPRINTS)))
COMPRESSED_FORMAT_SET_COUNT = (len(COMPRESSED_FORMATS) + 3) // 4
WIDE_ATTRIBUTES = 16
PATCH_ARRAY_FIRST_VERTEX = 256
ATTRIBUTE_ROW_BYTES = (WIDE_ATTRIBUTES - 1) * 16
PIXEL_MASK_PITCH = 320
ORDINARY_MASK_PITCH = IMAGE_WIDTH * 4 * 16
ORDINARY_DEPTH_PITCH = IMAGE_WIDTH * 4 * 4
POLYGON_CLEAR_DEPTH = Fraction(27, 64)
POLYGON_STENCIL = 0x6b
POINT_X = 1
POINT_Y = 1
INDEXED_BLEND_FORMATS = (35, 8, 26, 26)
INDEXED_BLEND_MASKS = (13, 14, 3, 12)
INDEXED_BLEND_SAMPLE_BYTES = (16, 4, 16, 16)
INDEXED_BLEND_CONSTANT = (0.25, 0.5, 0.75, 0.125)
ADVANCED_BLEND_EQUATIONS = (
    'multiply', 'screen', 'overlay', 'darken', 'lighten', 'colordodge', 'colorburn',
    'hardlight', 'softlight', 'difference', 'exclusion', 'hsl_hue', 'hsl_saturation',
    'hsl_color', 'hsl_luminosity',
)
UNIFORM_RECOVERY_CASES = (
    ('normal', None),
    ('read-fault', 'default'), ('normal-healthy', None),
    ('cancel', 'default'), ('normal-healthy', None),
    ('read-fault', 'ubo'), ('normal-healthy', None),
    ('cancel', 'ubo'), ('normal-healthy', None),
)
UNIFORM_RECOVERY_RECORDS = RECORDS * len(UNIFORM_RECOVERY_CASES)
VERTEX_MUTATION_RECORDS = 2 * RECORDS
VERTEX_MUTATION_XOR = 0x5aa55aa5
UNIFORM_REBIND_RECORDS = 2 * RECORDS
REBOUND_WINDOWS = {35: 23, 71: 72}
PATCH_LAYOUTS = {'full': (64, 32, 0), 'mixed': (60, 32, 120)}
LEVEL_ONE_MODES = {
    f'level-one-{winding}-{axis}': (winding, axis)
    for winding in ('ccw', 'cw') for axis in 'xyz'
}
TRIANGLE_FAN_MODES = {
    f'triangle-fan-{winding}-{axis}': (winding, axis)
    for winding in ('ccw', 'cw') for axis in 'xyz'
}
QUAD_FAN_MODES = {
    f'quad-fan-{winding}-{axis}': (winding, axis)
    for winding in ('ccw', 'cw') for axis in 'xyz'
}
POINT_COORDINATE_MODES = {
    f'point-{winding}-{axis}': (winding, axis)
    for winding in ('ccw', 'cw') for axis in 'xyz'
}
FRACTIONAL_EVEN_COORDINATE_MODES = {
    f'fractional-even-{winding}-{axis}': (winding, axis)
    for winding in ('ccw', 'cw') for axis in 'xyz'
}
FRACTIONAL_ODD_COORDINATE_MODES = {
    f'fractional-odd-{winding}-{axis}': (winding, axis)
    for winding in ('ccw', 'cw') for axis in 'xyz'
}
FRACTIONAL_COORDINATE_MODES = FRACTIONAL_EVEN_COORDINATE_MODES | FRACTIONAL_ODD_COORDINATE_MODES
ORDERED_COORDINATE_MODES = (
    LEVEL_ONE_MODES | TRIANGLE_FAN_MODES | QUAD_FAN_MODES | POINT_COORDINATE_MODES
    | FRACTIONAL_COORDINATE_MODES
)
POINT_MODES = {'point', *POINT_COORDINATE_MODES}
FULL_COORDINATE_SCISSOR_MODES = (
    QUAD_FAN_MODES.keys() | POINT_COORDINATE_MODES.keys() | FRACTIONAL_COORDINATE_MODES.keys()
)
DYNAMIC_LEVEL_MODES = {f'dynamic-level-{index}': index for index in range(4)}
AMPLIFICATION_LEVELS = {'amplification-8': 8, 'amplification-64': 64}
BOUNDING_BOX_MODE = 'bounding-box'
DEFINED_OUTER_LEVEL_COUNTS = (2, 3, 4)
TESSELLATION_SPACING = {
    'equal': 0, 'fractional-even': 1, 'fractional-odd': 2, 'point': 0, **dict.fromkeys(ORDERED_COORDINATE_MODES, 0),
    **dict.fromkeys(FRACTIONAL_EVEN_COORDINATE_MODES, 1),
    **dict.fromkeys(FRACTIONAL_ODD_COORDINATE_MODES, 2),
    **dict.fromkeys(DYNAMIC_LEVEL_MODES, 0),
    **dict.fromkeys(AMPLIFICATION_LEVELS, 0),
    BOUNDING_BOX_MODE: 0,
}
# Outer level one uses 1.25 (2 equal or 3 odd segments) or 2.25 (4 even
# segments). The other levels are 1.0. Isolines have one line, triangles
# have a center or a three-vertex inner ring, and quads have 1 or 4 interior
# vertices. With boundary B and V vertices there are 2V-B-2 triangles.
TESSELLATION_PRIMITIVES = {
    'equal': (2, 4, 5),
    'fractional-even': (4, 8, 10),
    'fractional-odd': (3, 9, 12),
    'point': (3, 5, 6),
    **dict.fromkeys(LEVEL_ONE_MODES, (1, 1, 2)),
    **dict.fromkeys(TRIANGLE_FAN_MODES | QUAD_FAN_MODES, (2, 4, 5)),
    **dict.fromkeys(POINT_COORDINATE_MODES, (3, 5, 6)),
    **dict.fromkeys(FRACTIONAL_EVEN_COORDINATE_MODES, (4, 8, 10)),
    **dict.fromkeys(FRACTIONAL_ODD_COORDINATE_MODES, (3, 9, 12)),
    **dict.fromkeys(DYNAMIC_LEVEL_MODES, (1, 1, 2)),
    **dict.fromkeys(AMPLIFICATION_LEVELS, (1, 1, 1)),
    BOUNDING_BOX_MODE: (1, 1, 2),
}
# The one-line fixture's edge positions at the configured level. Fractional
# spacing keeps the short segments at the ends and spaces all inner edges
# by the reciprocal of the level.
ISOLINE_EDGE_COORDINATES = {
    'equal': (0, Fraction(1, 2), 1),
    'fractional-even': (0, Fraction(1, 18), Fraction(1, 2), Fraction(17, 18), 1),
    'fractional-odd': (0, Fraction(1, 10), Fraction(9, 10), 1),
    'point': (0, Fraction(1, 2), 1),
    **dict.fromkeys(LEVEL_ONE_MODES, (0, 1)),
}
PATCH_ENDPOINT_VARIANTS = ('high', 'low', 'mutation')
PATCH_ENDPOINT_RECORDS = RECORDS * len(PATCH_ENDPOINT_VARIANTS)
CONTEXT_SWITCH_CASES = (
    (0, 'high', 'normal'), (1, 'low', 'normal'),
    (0, 'mutation', 'cancel'), (1, 'low', 'read-fault'),
    (0, 'mutation', 'normal-healthy'), (1, 'low', 'normal-healthy'),
)
CONTEXT_SWITCH_RECORDS = RECORDS * len(CONTEXT_SWITCH_CASES)
PAIRED_RECOVERY_CASES = (
    ('high', 'normal', None, None),
    ('low', VERTEX_READ_FAULT, 'vs', 'position'), ('low', 'normal-healthy', None, None),
    ('mutation', 'read-fault', 'tes', 'default'), ('mutation', 'normal-healthy', None, None),
    ('mutation', 'cancel', 'tes', 'default'), ('mutation', 'normal-healthy', None, None),
)
PAIRED_RECOVERY_RECORDS = RECORDS * len(PAIRED_RECOVERY_CASES)
TES_MUTATION_XOR = 0x5a5a5a5a
# Native stage ID and API binding for block11 in the linked ESSL recipe.
UNIFORM_TARGETS = {'vs': (0, 11), 'tcs': (4, 23), 'tes': (5, 35), 'gs': (3, 47), 'fs': (1, 71)}


def mesa_case(index, uniform_recovery, cross_context=False):
    if cross_context:
        return CONTEXT_SWITCH_CASES[index % len(CONTEXT_SWITCH_CASES)][2], 'default'
    if not uniform_recovery:
        return 'normal', None
    return UNIFORM_RECOVERY_CASES[index % len(UNIFORM_RECOVERY_CASES)]


def amplified_primitives(domain, level):
    # Equal spacing with every relevant level set to the same even integer.
    # Isolines have level lines of level segments. Triangle rings have edge
    # lengths level, level-2, ..., 2, followed by one center vertex.
    boundary = 3 * level
    interior = 1 + 3 * sum(range(2, level, 2))
    triangles = boundary + 2 * interior - 2
    return (level * level, triangles, 2 * level * level)[domain]


def mesa_records(value, memory, *, preflight=False, uniform_recovery=False, vertex_mutation=False,
                 patch_recipe=None, instance_divisor=False, pixel_mask=False, ordinary_domain=None,
                 attribute_capacity=False, uniform_rebind=False, patch_endpoints=False, cross_context=False,
                 tessellation_mode=None, paired_recovery=False, compressed_recovery=False, precision_recovery=False,
                 volume_recovery=False, cancel_held_read=False, ordinary_retry=False,
                 indexed_blend=False, advanced_blend=None,
                 advanced_srgb=False, advanced_barrier=False, polygon_offset=False, joint_sample_inputs=None,
                 attachmentless_sample_mode=None, joint_dither=None, joint_alpha_to_coverage=False):
    required_flags(value, dict(cpuPreflight=preflight))
    ordinary = ordinary_domain is not None
    read_recovery = compressed_recovery or precision_recovery or volume_recovery
    require(not cancel_held_read or read_recovery, 'cancellation requires a read recovery recipe')
    if ordinary:
        require(ordinary_domain in range(RECORDS) and pixel_mask, 'invalid ordinary Gallium draw domain')
    attachmentless = attachmentless_sample_mode is not None
    if attachmentless:
        require(attachmentless_sample_mode in (0, 1, 2) and ordinary_domain == 1 and
                not (indexed_blend or advanced_blend or polygon_offset or read_recovery),
                'attachmentless replay requires an unblended triangular patch')
    require(not indexed_blend or (ordinary and (indexed_blend is True or indexed_blend == 'signed')),
            'indexed blend requires an ordinary Gallium draw with known output types')
    require(not advanced_blend or (ordinary and not indexed_blend and advanced_blend in ADVANCED_BLEND_EQUATIONS),
            'invalid advanced blend draw')
    require(not joint_sample_inputs or (advanced_blend and not (advanced_srgb or advanced_barrier)),
            'joint sample inputs require one linear advanced blend draw')
    require(joint_dither is None or (joint_dither in ('off', 'on') and joint_sample_inputs == 'qualifiers'
                                     and advanced_blend == 'multiply'), 'invalid joint dither recipe')
    require(not joint_alpha_to_coverage or (joint_sample_inputs == 'qualifiers' and advanced_blend == 'multiply'),
            'invalid joint alpha-to-coverage recipe')
    if polygon_offset:
        require(ordinary_domain == 1 and tessellation_mode is None, 'polygon offset requires the ordinary triangle')
    if tessellation_mode is not None:
        require(ordinary and patch_recipe in PATCH_LAYOUTS and patch_endpoints and
                tessellation_mode in TESSELLATION_SPACING, 'tessellation mode requires an ordinary patch draw')
    if tessellation_mode in DYNAMIC_LEVEL_MODES:
        require(DYNAMIC_LEVEL_MODES[tessellation_mode] < DEFINED_OUTER_LEVEL_COUNTS[ordinary_domain],
                'outer tessellation level is undefined for the draw domain')
    if tessellation_mode in TRIANGLE_FAN_MODES:
        require(ordinary_domain == 1, 'triangle-fan coordinates require a triangle draw')
    if tessellation_mode in QUAD_FAN_MODES:
        require(ordinary_domain == 2, 'quad-fan coordinates require a quad draw')
    if tessellation_mode in POINT_COORDINATE_MODES:
        require(ordinary_domain in (1, 2), 'ordered point coordinates require a triangle or quad draw')
    if tessellation_mode in FRACTIONAL_COORDINATE_MODES:
        require(ordinary_domain in (1, 2), 'fractional coordinates require a triangle or quad draw')
    fields = {'context', 'cpuPreflight', 'records'}
    if 'galliumInputs' in value:
        required_flags(value, {'galliumInputs': True})
        fields.add('galliumInputs')
    if ordinary:
        required_flags(value, dict(ordinaryDraw=True, galliumInputs=True))
        fields.add('ordinaryDraw')
    if advanced_barrier:
        require(advanced_blend, 'framebuffer barrier requires advanced blend')
        required_flags(value, dict(framebufferBarrier=True))
        fields.add('framebufferBarrier')
    if read_recovery:
        require(ordinary and not preflight and sum((precision_recovery, compressed_recovery, volume_recovery)) == 1,
                'read recovery requires one live ordinary draw recipe')
        name = 'volume' if volume_recovery else 'precision' if precision_recovery else 'compressed'
        field = name + ('ReadCancelRecovery' if cancel_held_read else 'ReadFaultRecovery')
        required_flags(value, {field: True})
        fields.add(field)
    if cross_context:
        require(patch_recipe in PATCH_LAYOUTS and patch_endpoints and not (ordinary or uniform_recovery),
                'context switching requires original patch endpoints')
        required_flags(value, {'galliumInputs': True})
        fields.add('alternateContext')
    if paired_recovery:
        require(patch_recipe in PATCH_LAYOUTS and patch_endpoints and not (ordinary or uniform_recovery or cross_context),
                'paired recovery requires original patch endpoints')
        required_flags(value, {'galliumInputs': True})
    require(set(value) == fields, 'invalid Mesa geometry recipe')
    context = uint(value['context'])
    records = value['records']
    row_fields = {'record', 'domain', 'pass', 'generation', 'images'}
    if polygon_offset:
        row_fields.add('depth')
    if cross_context:
        alternate = uint(value['alternateContext'])
        require(alternate and alternate != context, 'the two Gallium context IDs must be distinct')
        contexts = (context, alternate)
        row_fields.add('context')
        per_domain = len(CONTEXT_SWITCH_CASES)
    elif paired_recovery:
        per_domain = len(PAIRED_RECOVERY_CASES)
    elif patch_endpoints:
        require(patch_recipe in PATCH_LAYOUTS, 'original TES endpoints require a defined patch layout')
        per_domain = len(PATCH_ENDPOINT_VARIANTS)
    else:
        per_domain = len(UNIFORM_RECOVERY_CASES) if uniform_recovery else 2 if vertex_mutation or uniform_rebind else 1
    count = (2 if advanced_barrier or read_recovery else 1) if ordinary else RECORDS * per_domain
    require(context and type(records) is list and len(records) == count, 'invalid Mesa geometry record set')
    pitch = ORDINARY_MASK_PITCH if ordinary else PIXEL_MASK_PITCH if pixel_mask else FRAME_PITCH
    offset = 0 if ordinary else IMAGE_OFFSET
    rows, allocations = [], set()
    backing = {(start, end) for start, end, _ in memory.ranges}
    expected_images = 0 if attachmentless else 1 if advanced_blend else 4
    require(type(ordinary_retry) is bool and (not ordinary_retry or
            (ordinary_domain == 1 and count == 1 and not preflight and not advanced_blend)),
            'retry must describe the second live triangle draw separately')
    for index, row in enumerate(records, start=int(ordinary_retry)):
        require(type(row) is dict and set(row) == row_fields,
                'invalid Mesa geometry record fields')
        domain = ordinary_domain if ordinary else index // per_domain
        variant = index % per_domain
        ordinary_pass = (2 if advanced_blend else 1) + index
        required_flags(row, {'record': index, 'domain': domain, 'pass': ordinary_pass if ordinary else 11 + index,
                             'generation': ordinary_pass if ordinary else 41 + index})
        if cross_context:
            assigned, endpoint, _ = CONTEXT_SWITCH_CASES[variant]
            required_flags(row, {'context': contexts[assigned]})
        images = row['images']
        require(type(images) is list and len(images) == expected_images,
                'the original recipe has the wrong number of images')
        shared = advanced_barrier and index == 1
        if shared:
            require(images == records[0]['images'], 'framebuffer barrier changed the original color attachment')
        attachments = images + [row['depth']] if polygon_offset else images
        for attachment, image in enumerate(attachments):
            require(type(image) is dict and set(image) == {'allocation', 'allocationBytes', 'imageOffset', 'imageBytes'},
                    'invalid original Mesa image view')
            start, size = uint(image['allocation'], 64), uint(image['allocationBytes'], 64)
            image_pitch = IMAGE_WIDTH * 4 * INDEXED_BLEND_SAMPLE_BYTES[attachment] if indexed_blend else pitch
            if attachment == 4:
                image_pitch = ORDINARY_DEPTH_PITCH
            elif advanced_blend and (advanced_srgb or joint_dither is not None):
                image_pitch = IMAGE_WIDTH * 4 * 4
            required_flags(image, dict(imageOffset=offset, imageBytes=image_pitch * IMAGE_HEIGHT))
            require(start and not start & 4095 and size == 4096 and start + size <= 1 << 32 and
                    (start, start + size) in backing and (shared or start not in allocations),
                    'missing or aliased original Mesa image backing')
            allocations.add(start)
            if attachment == 4:
                expected = expected_polygon_depth(rendered=False)
            elif indexed_blend:
                expected = indexed_blend_image(attachment, rendered=False)
            elif advanced_blend:
                expected = (advanced_blend_clear(advanced_srgb, rgba8=joint_dither is not None) * 64).ljust(size, b'\xa5')
            else:
                expected = (expected_image(attachment, pixel_mask=True, ordinary=True, rendered=False)
                            if ordinary else b'\xa5' * size)
            require(memory.read(start, size) == expected, 'original Mesa image changed before execution')
        rows.append(dict(row))
        if attachmentless:
            rows[-1]['attachmentlessSampleMode'] = attachmentless_sample_mode
        else:
            rows[-1].update(images[0])
        if ordinary:
            rows[-1]['ordinaryDraw'] = True
        if indexed_blend:
            rows[-1]['indexedBlend'] = indexed_blend
        if advanced_blend:
            rows[-1].update(advancedBlend=advanced_blend, advancedSrgb=advanced_srgb,
                            jointSampleInputs=joint_sample_inputs)
            if joint_dither is not None:
                rows[-1]['jointDither'] = joint_dither == 'on'
            if joint_alpha_to_coverage:
                rows[-1]['jointAlphaToCoverage'] = True
        if advanced_barrier:
            rows[-1]['framebufferBarrier'] = True
        if value.get('galliumInputs'):
            rows[-1]['galliumInputs'] = True
        if vertex_mutation and index % per_domain:
            rows[-1]['vertexXor'] = VERTEX_MUTATION_XOR
        if uniform_rebind:
            rows[-1]['uniformRebound'] = bool(index % per_domain)
        if patch_recipe:
            rows[-1]['patchRecipe'] = patch_recipe
        if cross_context:
            rows[-1]['patchEndpoint'] = endpoint
        elif paired_recovery:
            rows[-1].update(patchEndpoint=PAIRED_RECOVERY_CASES[variant][0], pairedRecovery=True)
        elif patch_endpoints:
            rows[-1]['patchEndpoint'] = PATCH_ENDPOINT_VARIANTS[variant]
        if instance_divisor:
            rows[-1]['instanceDivisor'] = True
        if attribute_capacity:
            rows[-1]['attributeCapacity'] = True
        if pixel_mask:
            rows[-1]['pixelMask'] = True
        if tessellation_mode is not None:
            rows[-1].update(tessellationMode=tessellation_mode,
                            tessellationPrimitives=TESSELLATION_PRIMITIVES[tessellation_mode][domain])
        if tessellation_mode in AMPLIFICATION_LEVELS:
            rows[-1]['tessellationClipped'] = amplified_primitives(domain, AMPLIFICATION_LEVELS[tessellation_mode]) - 1
    return context, rows


def uniform_ubo_word(window, word):
    return 0x13579bdf + (1 + window * (16448 // 4) + word) * 33


def uniform_default_word(index, word, rebound, *, low_tes_endpoint=False, level_index=None):
    value = 0 if rebound and NAMES[index] == 'fs' else 0x76543210 - word - index * 4096
    if level_index is not None and NAMES[index] == 'tes' and word == 2:
        return (value & ~3) | level_index
    return value ^ 1 if low_tes_endpoint and NAMES[index] == 'tes' and word == 0 else value


def uniform_bindings(upper_geometry_bindings):
    if upper_geometry_bindings:
        return (*BINDINGS[:3], tuple(binding + 12 for binding in BINDINGS[3]), BINDINGS[4])
    return BINDINGS


def uniform_graph(read, roots, identity, *, bounded_draw=False, short_uniforms=False, rebound=False, upper_geometry_bindings=False,
                  low_tes_endpoint=False, level_index=None):
    layout_versions = (1, 3, 3, 2, 1)
    reflected_bindings = uniform_bindings(upper_geometry_bindings)
    windows = REBOUND_WINDOWS if rebound else {}
    masks, placed = {}, {}
    for stage, reflected in zip(STAGES, reflected_bindings):
        for api_binding in reflected:
            window = windows.get(api_binding, api_binding)
            masks[window] = masks.get(window, 0) | (1 << stage)
    spans = []
    lines = {stage: {} for stage, _ in UNIFORM_TARGETS.values()}
    final_bindings = dict(UNIFORM_TARGETS.values())
    if upper_geometry_bindings:
        final_bindings[UNIFORM_TARGETS['gs'][0]] = 59
    for index, (root_address, version, stage, reflected) in enumerate(zip(
            roots, layout_versions, STAGES, reflected_bindings)):
        root = struct.unpack('<16I', read(root_address, 64))
        root_version = version | (0x80 if bounded_draw else 0)
        require(root[:8] == (0x47555200 + root_version, 64, root_version, *identity, stage, 0xfff) and
                max(root[8:10]) < 1 << 30 and root[10] + 24 * 64 == root[11] and
                not root[12] and root[13] and root[14:] == (1, 0),
                f'{NAMES[index]} changed its GUR version, stage or original layout')
        slots = [word >> shift & 31 for word in root[8:10] for shift in range(0, 30, 5)]
        require(len(set(slots)) == 12 and max(slots) < 24, 'original Mesa UBO slots are not distinct')
        default = tuple(uniform_default_word(index, word, rebound, low_tes_endpoint=low_tes_endpoint,
                                             level_index=level_index)
                        for word in range(1024))
        bindings = [(root[13], 31, None, default)]
        for slot, api_binding in zip(slots, reflected):
            window = windows.get(api_binding, api_binding)
            count = 4095 if short_uniforms and api_binding == max(reflected) else 4096
            expected = tuple(uniform_ubo_word(window, word) for word in range(count))
            bindings.append((root[10] + slot * 64, slot, api_binding, expected))
        for record, slot, api_binding, expected in bindings:
            binding = struct.unpack('<16I', read(record, 64))
            base = binding[8]
            end = base + len(expected) * 4
            allocation_end = (end + 63) & ~63
            window = windows.get(api_binding, api_binding)
            mask = (1 << stage) if window is None else masks[window]
            require(base and not base & 255 and binding ==
                    (0x47554200 + version, 64, version, *identity, slot, mask,
                     base, end, 0, base, allocation_end, 0, 1, 0), f'{NAMES[index]} changed its GUB bounds or owner')
            if window in placed:
                require(placed[window] == (record, base), 'shared TCS/TES window must use one GUB3 entry')
            else:
                require(read(base, end - base) == struct.pack(f'<{len(expected)}I', *expected),
                        f'{NAMES[index]} original API uniform window changed')
                spans.append((base, allocation_end))
                if window is not None:
                    placed[window] = (record, base)
            if stage in lines and slot == 31:
                lines[stage]['default'] = end - 64
            if stage in lines and api_binding == final_bindings[stage]:
                lines[stage]['ubo'] = allocation_end - 64
    spans.sort()
    require(all(left_end <= right for (_, left_end), (right, _) in zip(spans, spans[1:])),
            'different original uniform views overlap in the placed graph')
    require(all(set(target) == {'default', 'ubo'} for target in lines.values()),
            'missing original stage default or final UBO view')
    return lines


def last_patch_vertex(input_vertices, index_size):
    if not index_size:
        return PATCH_ARRAY_FIRST_VERTEX + input_vertices - 1
    return input_vertices + {1: 0, 2: 256, 4: 65536}[index_size]


def vertex_attribute_row(vertex, *, full_patch=False):
    folded_vertex = vertex ^ (vertex >> 8) ^ (vertex >> 16)
    vertex_pattern = ((vertex << 20) | (folded_vertex if full_patch else 0)) & 0xffffffff
    return tuple(tuple((0x11111111 * component) ^ vertex_pattern ^ (slot * 0x10203)
                       for component in range(1, 5)) for slot in range(1, WIDE_ATTRIBUTES))


def fold_vertex_attributes(signature, vertex, *, full_patch=False):
    for index, words in enumerate(vertex_attribute_row(vertex, full_patch=full_patch)):
        signature = ((signature * 33) ^ words[index % 4]) & 0xffffffff
    return signature


def astc_linear(value):
    if value == 65535:
        return 1.0
    fraction = value / 65536
    _, exponent = math.frexp(fraction)
    half_step = math.ldexp(1.0, max(-24, exponent - 11))
    return math.floor(fraction / half_step) * half_step


def srgb_linear(byte):
    encoded = byte / 255
    return encoded / 12.92 if encoded <= 0.04045 else ((encoded + 0.055) / 1.055) ** 2.4


def compressed_catalog_texel(stage, mip, format_set):
    # Native stage IDs in original Gallium shader order, omitting the TCS
    # texture that keeps the tessellation levels at one.
    slot = (0, 5, 3, 1).index(stage)
    require(0 <= format_set < COMPRESSED_FORMAT_SET_COUNT, 'invalid compression format set')
    format_id = COMPRESSED_FORMATS[(4 * format_set + slot) % len(COMPRESSED_FORMATS)]
    return compressed_format_texel(format_id, mip)


def compressed_format_texel(format_id, mip):
    footprint = (0, 0)
    if format_id >= 65:
        footprint = ASTC_FOOTPRINTS[(format_id - 65) // 2]
        if mip < 2:
            # 4x4 weight grid, quantization method 2.
            color = ((34, 124, 186, 224), (237, 57, 97, 178))[mip]
            mode_bits = 0x42
            cem = 12
            endpoint_integers = bytes(byte for byte in color for _ in range(2))
        elif mip < 4:
            # Public-fixture-only blocks: 2x2 dual-plane weight grid with
            # high-precision quantization method 11 (mode 0x71f, 37 weight
            # bits); both endpoints match, so weights cannot change the color.
            color = ((201, 77, 145, 60), (90, 180, 33, 250))[mip - 2]
            mode_bits = 0x71f
            cem = 12
            endpoint_integers = bytes(byte for byte in color for _ in range(2))
        elif mip < 6:
            # Public-fixture-only blocks: LDR RGB direct endpoints (CEM 8),
            # six 8-bit endpoint integers (QUANT_256); both endpoints match.
            color = ((212, 96, 48, 255), (37, 158, 203, 255))[mip - 4]
            mode_bits = 0x42
            cem = 8
            endpoint_integers = bytes(byte for byte in color[:3] for _ in range(2))
        elif mip >= 8 and mip < 10:
            # Public-fixture-only blocks: LDR luminance+alpha endpoints
            # (CEM 4), four 8-bit endpoint integers (QUANT_256) ordered
            # L0,L1,A0,A1; both endpoints match.
            color = ((173, 173, 173, 64), (52, 52, 52, 231))[mip - 8]
            mode_bits = 0x42
            cem = 4
            endpoint_integers = bytes((color[0], color[0], color[3], color[3]))
        elif mip >= 10 and mip < 12:
            # Public-fixture-only blocks: LDR luminance endpoints (CEM 0),
            # two 8-bit endpoint integers (QUANT_256); both endpoints match.
            color = ((201, 201, 201, 255), (88, 88, 88, 255))[mip - 10]
            mode_bits = 0x42
            cem = 0
            endpoint_integers = bytes((color[0], color[0]))
        elif mip >= 12 and mip < 14:
            # Public-fixture-only blocks: LDR luminance endpoints (CEM 1).
            # The two QUANT_256 integers derive both endpoints; the low
            # delta bits are zero so both endpoints match.
            color = ((173, 173, 173, 255), (88, 88, 88, 255))[mip - 12]
            mode_bits = 0x42
            cem = 1
            endpoint_integers = bytes(((182, 128), (98, 64))[mip - 12])
        elif mip >= 14 and mip < 16:
            # Public-fixture-only blocks: HDR general blocks (CEM 9 RGB and
            # CEM 13 RGBA). The LDR endpoint unit unpacks base/offset pairs
            # and applies the blue contract (offset sum < 0), giving the
            # colors below at zero weight.
            color = ((124, 173, 174, 255), (74, 88, 74, 102))[mip - 14]
            mode_bits = 0x42
            cem = (9, 13)[mip - 14]
            endpoint_integers = bytes(((201, 77, 145, 201, 77, 145),
                                       (201, 77, 145, 60, 201, 77, 145, 60))[mip - 14])
        elif mip >= 34:
            # Public-fixture-only blocks: HDR RGBA endpoints (CEM 15),
            # unsupported like CEM 2/3/7/11/14 -> error color.
            color = (255, 0, 255, 255)
            mode_bits = 0x42
            cem = 15
            endpoint_integers = bytes(((201, 88, 201, 88, 201, 88, 201, 88),
                                        (88, 201, 88, 201, 88, 201, 88, 201))[mip - 34])
        elif mip >= 32:
            # Public-fixture-only blocks: HDR RGB endpoints (CEM 14),
            # unsupported like CEM 2/3/7/11 -> error color.
            color = (255, 0, 255, 255)
            mode_bits = 0x42
            cem = 14
            endpoint_integers = bytes(((201, 88, 201, 88, 201, 88, 201, 88),
                                        (88, 201, 88, 201, 88, 201, 88, 201))[mip - 32])
        elif mip >= 30:
            # Public-fixture-only blocks: HDR scaled RGBA endpoints
            # (CEM 11), unsupported like CEM 2/3/7 -> error color.
            color = (255, 0, 255, 255)
            mode_bits = 0x42
            cem = 11
            endpoint_integers = bytes(((201, 88, 201, 88, 201, 88),
                                        (88, 201, 88, 201, 88, 201))[mip - 30])
        elif mip >= 28:
            # Public-fixture-only blocks: HDR scaled RGB endpoints
            # (CEM 7), unsupported like CEM 2/3 -> error color.
            color = (255, 0, 255, 255)
            mode_bits = 0x42
            cem = 7
            endpoint_integers = bytes(((201, 88, 201, 88), (88, 201, 88, 201))[mip - 28])
        elif mip >= 26:
            # Public-fixture-only blocks: HDR luminance+alpha endpoints
            # (CEM 3), unsupported like CEM 2 -> error color.
            color = (255, 0, 255, 255)
            mode_bits = 0x42
            cem = 3
            endpoint_integers = bytes(((201, 201), (88, 88))[mip - 26])
        elif mip >= 24:
            # Public-fixture-only blocks: HDR luminance endpoints (CEM 2).
            # The LDR decoder reports the mode unsupported and supplies
            # the error color.
            color = (255, 0, 255, 255)
            mode_bits = 0x42
            cem = 2
            endpoint_integers = bytes(((201, 201), (88, 88))[mip - 24])
        elif mip >= 22:
            # Public-fixture-only blocks: scaled RGBA endpoints (CEM 10).
            # The fourth integer scales the first endpoint's RGB channels
            # ((v*scale)>>8); zero weights select it exactly.
            color = ((200, 76, 144, 60), (45, 90, 15, 200))[mip - 22]
            mode_bits = 0x42
            cem = 10
            endpoint_integers = bytes(((201, 77, 145, 255, 60, 60),
                                       (90, 180, 30, 128, 200, 200))[mip - 22])
        elif mip >= 20:
            # Public-fixture-only blocks: scaled luminance endpoints
            # (CEM 6). The fourth integer scales the first endpoint
            # ((v*scale)>>8); zero weights select it exactly.
            color = ((200, 76, 144, 255), (45, 90, 15, 255))[mip - 20]
            mode_bits = 0x42
            cem = 6
            endpoint_integers = bytes(((201, 77, 145, 255), (90, 180, 30, 128))[mip - 20])
        elif mip >= 18:
            # Public-fixture-only blocks: LDR luminance+alpha endpoints
            # (CEM 5). Endpoint integers are base/offset pairs (QUANT_256)
            # with zero offsets, so both endpoints match.
            color = ((173, 173, 173, 231), (52, 52, 52, 90))[mip - 18]
            mode_bits = 0x42
            cem = 5
            endpoint_integers = bytes(((90, 128, 206, 128), (104, 1, 180, 0))[mip - 18])
        elif mip >= 16:
            # Public-fixture-only blocks: two partitions with per-partition
            # formats (base class 3: CEM 12 and CEM 8), QUANT_16 endpoint
            # integers (four bits each, steps of 17) at 59 color bits.
            # Partition 0 is (85,170,136,255), partition 1 is
            # (34,221,119,255); seeds 0 and 3 place texel (2,2) in
            # partitions 0 and 1 (spec partition hash).
            color = ((85, 170, 136, 255), (34, 221, 119, 255))[mip - 16]
            quantized = (5, 5, 10, 10, 8, 8, 15, 15, 2, 2, 13, 13, 7, 7)
            block = bytearray(16)
            def put(pos, value, width):
                for bit in range(width):
                    if (value >> bit) & 1:
                        block[(pos + bit) // 8] |= 1 << ((pos + bit) % 8)
            pos = 0
            for field, width in zip((0x52, 1, 0 if mip == 16 else 3, 7), (11, 2, 10, 6)):
                put(pos, field, width)
                pos += width
            for value in quantized:
                put(pos, value, 4)
                pos += 4
            block = bytes(block)
            if format_id % 2 == 0:
                rgba = (*(srgb_linear(byte) for byte in color[:3]), color[3] / 255)
            else:
                rgba = tuple(astc_linear(257 * byte) for byte in color)
            return format_id, footprint, block, rgba
        else:
            # Public-fixture-only blocks: two partitions sharing CEM 12.
            # With 67 color bits the endpoint integers use QUANT_16 (four
            # bits each, steps of 17); partition 0 is (85,170,136,255) and
            # partition 1 is (34,221,119,255); seeds 0 and 3 place texel
            # (2,2) in partitions 0 and 1 (spec partition hash).
            color = ((85, 170, 136, 255), (34, 221, 119, 255))[mip - 6]
            quantized = (5, 5, 10, 10, 8, 8, 15, 15, 2, 2, 13, 13, 7, 7, 15, 15)
            block = bytearray(16)
            def put(pos, value, width):
                for bit in range(width):
                    if (value >> bit) & 1:
                        block[(pos + bit) // 8] |= 1 << ((pos + bit) % 8)
            pos = 0
            for field, width in zip((0x42, 1, 0 if mip == 6 else 3, 12 << 2), (11, 2, 10, 6)):
                put(pos, field, width)
                pos += width
            for value in quantized:
                put(pos, value, 4)
                pos += 4
            block = bytes(block)
            if format_id % 2 == 0:
                rgba = (*(srgb_linear(byte) for byte in color[:3]), color[3] / 255)
            else:
                rgba = tuple(astc_linear(257 * byte) for byte in color)
            return format_id, footprint, block, rgba
        block = (mode_bits | (cem << 13) | (int.from_bytes(endpoint_integers, 'little') << 17)).to_bytes(16, 'little')
        if format_id % 2 == 0:
            rgba = (*(srgb_linear(byte) for byte in color[:3]), color[3] / 255)
        else:
            rgba = tuple(astc_linear(257 * byte) for byte in color)
    elif format_id >= 60:
        signed = format_id in (61, 63)
        rg = format_id in (62, 63)
        red, green = (((51, -80), (-64, 32)) if signed else ((192, 48), (64, 100)))[mip]
        block = bytes([red & 255]) + bytes(7)
        if rg:
            block += bytes([green & 255]) + bytes(7)
        # EAC table zero, selector zero and encoded multiplier zero.
        denominator = 1023 if signed else 2047
        bias = 0 if signed else 4
        rgba = ((8 * red + bias - 3) / denominator, (8 * green + bias - 3) / denominator if rg else 0, 0, 1)
    else:
        if format_id in (56, 57):
            block = bytes.fromhex(('4060800200000000', '40608000ffff0000')[mip])
            # Five-bit differential bases with no deltas. In the second mip
            # selector 2 is transparent for a non-opaque block.
            colors = ((68, 101, 134, 255), (0, 0, 0, 0))[mip]
        else:
            r, g, b = ((4, 7, 10), (11, 5, 1))[mip]
            alpha = (108, 155)[mip] if format_id in (58, 59) else 255
            block = bytes([17 * r, 17 * g, 17 * b]) + bytes(5)
            if format_id in (58, 59):
                block = bytes([alpha]) + bytes(7) + block
            colors = (17 * r + 2, 17 * g + 2, 17 * b + 2, alpha)
        convert = srgb_linear if format_id in (55, 57, 59) else lambda byte: byte / 255
        rgba = (*(convert(byte) for byte in colors[:3]), colors[3] / 255)
    return format_id, footprint, block, rgba


def compressed_signature(stage, mip, format_set):
    _, _, _, rgba = compressed_catalog_texel(stage, mip, format_set)
    signature = bits(rgba[0])
    for value, rotation in zip(rgba[1:], (7, 13, 21)):
        word = bits(value)
        signature ^= ((word << rotation) | (word >> (32 - rotation))) & 0xffffffff
    return signature


def compressed_mip(stage, mip, format_set=None):
    width, height = 17 >> mip, 13 >> mip
    if format_set is not None and stage != 4:
        format_id, footprint, block, _ = compressed_catalog_texel(stage, mip, format_set)
    elif stage in (0, 5):
        format_id, footprint = (68, (5, 4)) if stage == 0 else (91, (12, 12))
        red, green = ((0x20, 0xa0), (0x80, 0x40))[mip]
        block = bytes.fromhex('fcfdffffffffffff') + struct.pack('<4H', red * 257, green * 257, 0, 65535)
    else:
        footprint = (0, 0)
        if stage == 4:
            format_id, block = 54, b'\xff' * 3 + b'\0' * 5
        elif stage == 3:
            format_id = 63
            block = bytes.fromhex(('7ff0ffffffffffff', '81f06db6db6db6db')[mip]) + b'\0' * 8
        else:
            require(stage == 1, 'invalid compressed graphics stage')
            format_id, block = 59, b'\0' * 9 + bytes((mip * 0x44,)) + b'\0' * 6
    bw, bh = footprint if footprint != (0, 0) else (4, 4)
    row = block * ((width + bw - 1) // bw)
    pitch = (len(row) + 63) & -64
    rows = (height + bh - 1) // bh
    padding = b'\xa5' * (pitch - len(row))
    return format_id, footprint, len(block), pitch, rows * pitch, (row + padding) * (rows - 1) + row


def check_texture_extent(memory, satp, identity, words, resource, binding, image, stage, domain, *, volume):
    stencil = domain == 1 and not volume
    target = 3 if volume else (0, 1, 2)[domain]
    extent = 256 if volume else 2 if stencil else 2048
    format_id = 3 if volume else 64 if stencil else 65
    layers = 256 if stencil else 1
    block = 1 if stencil or volume else 4
    texel_bytes = 4 if volume else 1 if stencil else 16
    level_count = 9 if volume else 1 if stencil else 12
    levels = []
    offset = 0
    for mip in range(level_count):
        edge = extent >> mip
        blocks = (edge + block - 1) // block
        pitch = max(64, blocks * texel_bytes)
        plane_pitch = pitch * blocks
        planes = edge if volume else (1, 256, 6)[domain]
        last_texel = (planes - 1) * plane_pitch + (blocks - 1) * (pitch + texel_bytes)
        levels.append((edge, pitch, plane_pitch, offset, last_texel))
        offset += plane_pitch * planes
    last_offset, last_texel = levels[-1][3:]
    size = last_offset + last_texel + texel_bytes
    base = image[15]
    allocation = (base, base + size, 0)
    require(binding[10:12] == (int(stencil), target) and
            image[:18] == (0x47584901, 128, 1, *identity, binding[8], target, format_id,
                           0, level_count - 1, extent, extent, extent if volume else 1, layers, *allocation) and
            image[20:23] == (image[19] + 16 * 128, 0, 0) and
            image[23:32] == (1, 0, 1, 2, 3, 0, 0, 0, 0),
            f'stage {stage} changed its maximum texture view')
    address = physical(memory, satp, base, size, 3)
    require(not address % 4096, 'texture view moved away from the original allocation base')
    for mip, (edge, pitch, plane_pitch, offset, _) in enumerate(levels):
        level_index = image[22] + mip
        level = words(image[19] + level_index * 128, 32)
        footprint = 0 if block == 1 else block
        require(level == (0x47584c01, 128, 1, *identity, level_index, target, mip, *allocation,
                          base + offset, edge, edge, edge if volume else 1, layers, pitch, 0,
                          plane_pitch if volume else 0, 0, plane_pitch if target and not volume else 0, 0,
                          0, texel_bytes, 0, 0, 0, footprint, footprint, 0, 0),
                f'stage {stage} changed its maximum texture level {mip}')
    if stencil:
        samples = [(last_texel, bytes((1 if stage == 4 else 128 + stage,)))]
    elif volume:
        samples = [
            (levels[0][4], bytes((255, 64, 32, 255))),
            (last_offset + last_texel, bytes((32, 192, 128, 255))),
        ]
    else:
        header = bytes.fromhex('fcfdffffffffffff')
        samples = [
            (levels[0][4], header + struct.pack('<4H', 0xffff, 0x4000, 0x0100, 0xffff)),
            (last_offset + last_texel, header + struct.pack('<4H', 0x2000, 0xc000, 0x8000, 0xffff)),
        ]
    for texel, expected in samples:
        require(memory.read(address + texel - texel_bytes, texel_bytes) == b'\xa5' * texel_bytes and
                memory.read(address + texel, texel_bytes) == expected,
                f'stage {stage} changed the last original texel or its guard')
    sampler = words(resource[14] + binding[9] * 64, 16)
    require(sampler == (0x47585301, 64, 1, *identity, binding[9], 0 if stencil else 2,
                        0, 1, 1, int(volume), 0, bits(float(level_count - 1)), 0, 0),
            f'stage {stage} changed the maximum texture sampler')
    return address


def volume_mip(stage, mip):
    width, height, depth = ((9, 9, 5), (4, 4, 2))[mip]
    row_pitch, slice_pitch = 64, height * 64
    extent = (depth - 1) * slice_pitch + (height - 1) * row_pitch + width * 4
    data = bytearray(b'\xa5' * extent)
    for z in range(depth):
        for y in range(height):
            for x in range(width):
                value = 2 + stage + 43 * mip + 11 * z + 7 * y + x
                red = 255 * ((mip, z, y, x) == (1, 0, 1, 1)) if stage == 4 else value
                struct.pack_into('<4B', data, z * slice_pitch + y * row_pitch + 4 * x,
                                 red, value + 29, value + 59, 255)
    return data


def checked_texture_graph(memory, satp, identity, geometry, words, row, *, bounded_draw=False):
    colors = (0x000000ff, 0x0000ff00, 0xff000003, 0xffff0000, 0xff0000ff, 0xff00ff00)
    first_array_colors = (0x11000080, 0x22008000, 0x33000044, 0x44550000, 0x550000ff, 0x66006000)
    domain = row['domain']
    layered = row.get('layeredTextures', False)
    texture_extents = row.get('textureExtents', False)
    multisample = row.get('multisampleTextures', False)
    border = row.get('borderTextures', False)
    sampler_arrays = row.get('samplerArrays', False)
    buffers = row.get('bufferTextures', False)
    gather = row.get('gatherTextures', False)
    compressed = row.get('compressedTextures', False)
    volume = row.get('volumeTextures', False)
    projective_shadow = row.get('projectiveShadowTextures', False)
    shadow = row.get('shadowGatherTextures', False) or projective_shadow
    shadow_domain = 0 if projective_shadow else domain
    ordinary = row.get('ordinaryDraw', False)
    if ordinary:
        require(sum((sampler_arrays, buffers, multisample, layered, gather, border, shadow, compressed,
                     volume, bool(texture_extents))) == 1,
                'unexpected ordinary texture fixture')
        units = tuple(range(16)) if sampler_arrays else (0,)
    else:
        units = tuple(range(80, 96)) if sampler_arrays else (*range(15), 95)
    selected_unit = units[-1]
    first_array_unit = units[0] if sampler_arrays else None
    active_bits = (1 << len(units)) - 1
    expected_map = tuple(sum(unit << (7 * offset) for offset, unit in enumerate(units[start:start + 4]))
                         for start in range(0, 32, 4))
    sample_count = 4 if domain == 2 else 2
    ms_layers = 2 if domain else 1
    stride = 192 if layered and domain != 1 else 64
    sample_pitch = 128 if ordinary else 32
    if multisample:
        stride = sample_pitch * ms_layers * sample_count
    original_page = None
    ordinary_pages = set()
    fragment_line = None
    for stage, color in enumerate(colors):
        first = (181 + 10 * stage) if stage < 3 else (226 + 10 * (stage - 3))
        root, active, *mapping = geometry[first:first + 10]
        if ordinary and stage == 2:
            require(root == active == 0 and not any(mapping), 'ordinary graphics draw acquired compute textures')
            continue
        require(active == active_bits and tuple(mapping) == expected_map, f'checked stage {stage} changed its API map')
        resource = words(root, 32)
        policy = 0x80 if bounded_draw else 0
        require(resource[:8] == (0x47585202 | policy, 128, 1 | policy, *identity, stage, len(units)) and
                resource[18:27] == (active, *mapping), f'checked stage {stage} changed its root')
        for slot, unit in enumerate(units):
            binding = words(resource[8] + slot * 64, 16)
            require(binding[:8] == (0x47584202, 64, 1, *identity, stage, unit),
                    f'checked stage {stage} changed binding {unit}')
            image = words(resource[11] + binding[8] * 128, 32)
            if texture_extents:
                volume = texture_extents == 'volume'
                address = check_texture_extent(memory, satp, identity, words, resource, binding, image, stage, domain,
                                               volume=volume)
                if domain == 1 and not volume:
                    require(address not in ordinary_pages, 'stencil stages lost their distinct original views')
                    ordinary_pages.add(address)
                else:
                    if original_page is None:
                        original_page = address
                    require(address == original_page, 'stages lost their shared read-only texture')
                continue
            level = words(image[19] + image[22] * 128, 32)
            target, kind, format_id, width, height, layers = 0, 0, 3, 1, 1, 1
            pitch, plane_pitch, texel_bytes = 4, 0, 4
            depth, slice_pitch = 1, 0
            encoded_buffer = (0, 0, 0)
            encoded_multisample = (0, 0)
            block_4x4 = 0
            footprint = (0, 0)
            mip = None
            if unit == selected_unit and buffers:
                target, pitch = 5, 0
                encoded_buffer = (2, 8, 0)
                expected = struct.pack('<2I', 0xff000000, color)
                empty_sampler = (resource[14:18] == (0,) * 4 if ordinary else
                                 words(resource[14] + binding[9] * 64, 16) == (0,) * 16)
                require(empty_sampler,
                        f'checked buffer stage {stage} acquired a sampler')
            elif unit == selected_unit and compressed:
                width, height = 17, 13
                format_set = row.get('compressedFormatSet')
                format_id, footprint, texel_bytes, pitch, mip_offset, expected = compressed_mip(stage, 0, format_set)
                _, _, _, mip_pitch, _, mip = compressed_mip(stage, 1, format_set)
                block_4x4 = int(footprint == (0, 0))
            elif unit == selected_unit and volume:
                target, width, height, depth = 3, 9, 9, 5
                pitch, slice_pitch = 64, 576
                expected, mip = (volume_mip(stage, level_index) for level_index in (0, 1))
                mip_offset = 5 * slice_pitch
            elif unit == selected_unit and gather:
                width = height = 4
                pitch = 16
                texels = []
                for texel in range(16):
                    ramp = 3 * texel + stage
                    red = 16 + ramp if stage != 4 else 255 * (texel == (9, 4, 1)[domain])
                    texels.extend((red, 70 + ramp, 130 + ramp, 255))
                expected = bytes(texels)
            elif unit == selected_unit and shadow:
                target, format_id = (0, 1, 4)[shadow_domain], 49
                width = height = 4
                layers = 2 if shadow_domain else 1
                pitch, texel_bytes = 64, 2
                plane_pitch = 4 * pitch if shadow_domain else 0
                planes = (1, 2, 12)[shadow_domain]
                expected = bytearray([0xa5] * ((planes - 1) * plane_pitch + 3 * pitch + 8))
                for plane in range(planes):
                    for y in range(height):
                        for x in range(width):
                            passes = stage == 4 or (x + 2 * y + stage + plane) & 2
                            struct.pack_into('<H', expected, plane * plane_pitch + y * pitch + 2 * x,
                                             0xc000 if passes else 0x4000)
            elif unit == selected_unit and layered:
                width = height = layers = 2
                stencil = domain == 1
                planes = 2 if stencil else 12
                if stencil:
                    target, kind, format_id = 1, 1, 64
                    pitch, plane_pitch, texel_bytes = 2, 4, 1
                else:
                    target, pitch, plane_pitch = 4, 8, 16
                if ordinary:
                    pitch, plane_pitch = 64, 128
                expected = bytearray([0xa5] * ((planes - 1) * plane_pitch + pitch + 2 * texel_bytes))
                for texel in range(planes * 4):
                    plane, coordinate = divmod(texel, 4)
                    y, x = divmod(coordinate, 2)
                    offset = plane * plane_pitch + y * pitch + x * texel_bytes
                    if stencil:
                        expected[offset] = int(texel == 5) if stage == 4 else 31 + 8 * stage + texel
                    else:
                        ramp = texel + stage
                        face = 4 if domain == 0 else 7
                        red = 16 + ramp if stage != 4 else 255 * (plane == face)
                        struct.pack_into('<4B', expected, offset, red, 70 + ramp, 130 + ramp, 255)
                if ordinary:
                    first_face = 1 if stencil else 6
                    mip_offset = (first_face + planes) * plane_pitch - first_face * 64
                    mip = bytearray([0xa5] * ((planes - 1) * 64 + texel_bytes))
                    for plane in range(planes):
                        face = first_face + plane
                        mip[plane * 64] = 128 + face + stage
                        if not stencil:
                            mip[plane * 64 + 1:plane * 64 + 4] = bytes((16 + face, 32 + stage, 255))
            elif unit == selected_unit and multisample:
                target = 7 if domain else 6
                width, height, layers = 3, 2, ms_layers
                pitch, plane_pitch = sample_pitch // 2, sample_pitch * sample_count if domain else 0
                encoded_multisample = (sample_count, sample_pitch)
                expected = bytearray([0xa5] * (stride - pitch + 12))
                for plane in range(layers * sample_count):
                    for y in range(height):
                        for x in range(width):
                            ramp = 6 * plane + 3 * y + x + stage
                            control = (plane, y, x) == (layers * sample_count - 1, 1, 2)
                            red = 16 + ramp if stage != 4 else 255 * control
                            struct.pack_into('<4B', expected, sample_pitch * plane + pitch * y + 4 * x,
                                             red, 70 + ramp, 130 + ramp, 255)
                sampler = words(resource[14] + binding[9] * 64, 16)
                require(sampler[7:] == (0,) * 9, f'checked multisample stage {stage} inherited sampler state')
            elif unit == selected_unit and border:
                shared_exponent = ordinary and domain == 0
                if domain == 1:
                    kind, format_id = 1, 22
                    if ordinary:
                        pitch = 64
                if shared_exponent:
                    format_id, pitch = 48, 64
                expected = struct.pack('<I', 0x7e020080 if shared_exponent else color)
                handle = 2 * slot
                sampler = words(resource[14] + handle * 64, 32)
                filter_mode = int(domain == 2)
                float_color = tuple(map(bits, (1 if stage == 4 else 0.25, 0.5, 0.75, 1)))
                integer_color = (1 if stage == 4 else 16 + stage, 300 + stage, 130 + stage, 0xabc)
                if shared_exponent:
                    float_color = tuple(map(bits, (1 if stage == 4 else 65536, -0.0, 0.37, 0.25)))
                if ordinary:
                    if domain == 1:
                        float_color = (0,) * 4
                    else:
                        integer_color = (0,) * 4
                require(binding[9] == handle and resource[16:18] == (resource[14] + len(units) * 128, 0) and
                        sampler == (0x47585302, 128, 1, *identity, handle, filter_mode, filter_mode, 3, 1, 0,
                                    0, 0, 0, 0, *float_color, *integer_color, *(0,) * 8),
                        f'checked stage {stage} changed the retained border sampler')
            elif unit == first_array_unit:
                width, pitch = 2, 8
                expected = struct.pack('<2I', first_array_colors[stage], first_array_colors[stage])
            elif ordinary:
                expected = struct.pack('<I', color if unit == selected_unit else 0xff000000)
            else:
                expected = struct.pack('<I', color if unit == 95 else 0xff000000) + b'\xa5' * 60
            length = len(expected)
            span = mip_offset + len(mip) if mip is not None else length
            extent = (level[12], level[12] + span, 0)
            require(binding[10:12] == (kind, target) and
                    image[:15] == (0x47584901, 128, 1, *identity, binding[8], target, format_id,
                                   0, int(mip is not None), width, height, depth, layers) and
                    image[15:18] == extent and image[28:31] == encoded_buffer and
                    level[:9] == (0x47584c01, 128, 1, *identity, image[22], target, 0) and
                    level[9:12] == extent and level[13:28] == (
                        width, height, depth, layers, pitch, 0, slice_pitch, 0, plane_pitch, 0, block_4x4, texel_bytes,
                        *encoded_buffer) and level[28:30] == footprint and
                    level[30:32] == encoded_multisample,
                    f'checked stage {stage} changed the view for unit {unit}')
            address = physical(memory, satp, level[12], length, 3)
            if ordinary:
                offset = 64 if buffers else sample_pitch * sample_count if multisample and domain else 0
                if shadow:
                    offset = (0, 1, 6)[shadow_domain] * plane_pitch
                if mip is not None:
                    if compressed:
                        second_layout = (8, 6, 1, 1, mip_pitch, 0, 0, 0, 0, 0, block_4x4, texel_bytes, 0, 0, 0)
                    elif volume:
                        second_layout = (4, 4, 2, 1, 64, 0, 256, 0, 0, 0, 0, 4, 0, 0, 0)
                    else:
                        offset = first_face * plane_pitch
                        second_layout = (1, 1, 1, layers, 64, 0, 0, 0, 64, 0, 0, texel_bytes, 0, 0, 0)
                    second = words(image[19] + (image[22] + 1) * 128, 32)
                    require(second[:13] == (0x47584c01, 128, 1, *identity, image[22] + 1, target, 1,
                                            *extent, level[12] + mip_offset) and
                            second[13:28] == second_layout and second[28:32] == (*footprint, 0, 0),
                            f'ordinary stage {stage} changed its second mip view')
                    second_address = physical(memory, satp, second[12], len(mip), 3)
                    require(second_address == address + mip_offset and memory.read(second_address, len(mip)) == mip,
                            f'ordinary stage {stage} changed second mip texels')
                    if compressed and stage == 1:
                        # The original nearest lookup is at (0.97, 0.96), in the bottom-right block.
                        mip_address, mip_data = (address, expected) if domain == 1 else (second_address, mip)
                        fragment_line = (mip_address + len(mip_data) - texel_bytes) & ~63
                    elif volume and stage == 1:
                        # At mip 1 the projected offset selects (1,1,3).
                        # R mirrors to slice zero. Translate that texel,
                        # independently of the line requested by the DUT.
                        fragment_line = (second_address + second[17] + 4) & ~63
                require(image[23:28] == (1, 0, 1, 2, 3) and address % 4096 == offset and
                        address >> 12 not in ordinary_pages and memory.read(address, length) == expected,
                        f'ordinary stage {stage} changed the original view or texels for slot {unit}')
                ordinary_pages.add(address >> 12)
                if sampler_arrays:
                    sampler = words(resource[14] + binding[9] * 64, 16)
                    require(sampler == (0x47585301, 64, 1, *identity, binding[9], 1, 1, 1, 1, 0,
                                        0, bits(4.0), 0, 0),
                            f'ordinary stage {stage} changed its bound sampler state')
                if layered:
                    sampler = words(resource[14] + binding[9] * 64, 16)
                    require(sampler == (0x47585301, 64, 1, *identity, binding[9], 2, 0, 1, 1, 0, 0, 0, 0, 0),
                            f'ordinary stage {stage} changed its layered sampler state')
                if compressed:
                    sampler = words(resource[14] + binding[9] * 64, 16)
                    require(sampler == (0x47585301, 64, 1, *identity, binding[9], 2, 0, 1, 1, 0,
                                        0, bits(1.0), 0, 0),
                            f'ordinary stage {stage} changed its compressed mip sampler state')
                if gather:
                    sampler = words(resource[14] + binding[9] * 64, 16)
                    require(sampler == (0x47585301, 64, 1, *identity, binding[9], 1, 1, *(0,) * 7),
                            f'ordinary stage {stage} changed its gather sampler state')
                if volume:
                    sampler = words(resource[14] + binding[9] * 64, 16)
                    require(sampler == (0x47585301, 64, 1, *identity, binding[9], 2, 0, 1, 1, 2,
                                        0, bits(1.0), 0, 0),
                            f'ordinary stage {stage} changed its volume sampler state')
                if shadow:
                    sampler = words(resource[14] + binding[9] * 64, 16)
                    wrap = int(shadow_domain == 2)
                    require(sampler == (0x47585301, 64, 1, *identity, binding[9], 1, 1, wrap, wrap,
                                        0, 0, 0, 1, 1),
                            f'ordinary stage {stage} changed its depth compare state')
                continue
            original_offset = 64 + stride * (1 + stage) if unit == 95 else 64
            if unit == first_array_unit:
                original_offset += stride * (1 + len(colors) + stage)
            require(address % 4096 == original_offset,
                    f'checked stage {stage} changed the original window for unit {unit}')
            if original_page is None:
                original_page = address & ~4095
            require(address & ~4095 == original_page and memory.read(address, length) == expected,
                    f'checked stage {stage} changed the original texels for unit {unit}')
    return fragment_line


def protected_graph(memory, regs, context, row, code, *, abi10_profile=False, bounded_draw=False):
    """Walk the actual command, owner relocations and Sv32 permissions."""
    satp = regs[0x14c]
    domain = row['domain']
    identity = (context, row['pass'], row['generation'])
    instance_divisor = row.get('instanceDivisor', False)
    instanced_patches = row.get('instancedPatches', False)
    instances = 3 if instanced_patches else 5 if instance_divisor else 1
    divisor = 2 if instance_divisor else 0
    pixel_mask = row.get('pixelMask', False)
    ordinary = row.get('ordinaryDraw', False)
    indexed_blend = row.get('indexedBlend', False)
    advanced_blend = row.get('advancedBlend')
    varying_capacity = row.get('varyingCapacity', False)
    attachmentless = 'attachmentlessSampleMode' in row
    attachment_version = 2 if attachmentless or indexed_blend or advanced_blend or \
        row.get('checkedTextures', False) or row.get('ordinaryGsDraw', False) else 1
    center = -0.25 if pixel_mask else -0.375

    def read(address, count, permission=3):
        return memory.read(physical(memory, satp, address, count, permission), count)

    def words(address, count):
        return struct.unpack(f'<{count}I', read(address, count * 4))

    job = words(regs[0xf4], 128)
    require(job[:3] == (0x474e5107 + domain, 512, 3) and job[24:27] ==
            (context, row['generation'], row['pass']) and all(job[i] == 1 for i in (17, 31, 34, 35, 40)) and
            job[36] == attachment_version,
            'published GNQ lost its original Mesa identity or domain')
    two_patches = row.get('ordinaryTwoPatches', False)
    patches_per_instance = 2 if two_patches else 1
    patch_count = patches_per_instance * instances
    entry = words(job[28] + 64, 16)
    invocation = (row['pass'], 0) if ordinary else (row['record'] + 3, 1)
    require(entry[:5] == (0, 0, *invocation, 3) and entry[6:10] == (0, instances, 0, patches_per_instance) and
            entry[11] == patch_count,
            'published GVM lost the original instance/patch ordinal')
    sequence = words(job[16], 512)
    require(sequence[:3] == (0x474e5407 + domain, 2048, 7 + domain) and sequence[16] == patch_count and
            sequence[509] == entry[12] and (sequence[499] == sequence[504] == 3 or
            (row.get('ordinaryGsDraw', False) and sequence[499] == sequence[504] == 0)),
            'published GNT lost its original patch range or TCS/TES roots')
    require(sequence[501:504] == sequence[506:509] == (0, 0, 0),
            'published GNT treats read-only uniforms as writable scratch')
    tessellation_mode = row.get('tessellationMode', 'equal')
    point = tessellation_mode in POINT_MODES
    point_word = 221 if domain else 220
    require(sequence[point_word:point_word + 2] == (int(point), TESSELLATION_SPACING[tessellation_mode]),
            'published GNT changed the original TES point mode or spacing')
    if domain:
        require(sequence[214] == int(tessellation_mode == 'fractional-odd' or
                                     ORDERED_COORDINATE_MODES.get(tessellation_mode, (None, None))[0] == 'cw'),
                'published GNT changed the original TES winding')
    if ordinary:
        viewport = 484 if domain == 0 else 485
        discard = row.get('rasterDiscard', False)
        scissor = (1, 4, 4, 0, 0) if tessellation_mode in FULL_COORDINATE_SCISSOR_MODES else (1, 3, 3, 1, 1)
        if discard:
            scissor = (0, 0, 0, 0, 0)
        depth = (bits(1.0), 0) if discard else (bits(0.75), bits(0.25))
        require(sequence[32:37] == scissor and
                sequence[viewport:viewport + 7] == (4, 4, *depth, 1, 0, 0),
                'published GNT lost Gallium scissor or viewport state')
        if shape := row.get('wideRasterShape'):
            line_width, point_size = (3.0, 1.0) if shape == 'line' else (7.0, 3.0)
            require(sequence[24:28] == (1, 0, bits(line_width), bits(point_size)),
                    'published GNT lost the original cull mode, front face or raster widths')
        if 'depth' in row:
            require(sequence[28:31] == (1, bits(0.5), bits(-262144.0)) and sequence[39] == 2,
                    'published GNT lost the original polygon offset')
    if patch_recipe := row.get('patchRecipe'):
        patch_layout = 217 if domain else 216
        require(sequence[patch_layout:patch_layout + 3] == PATCH_LAYOUTS[patch_recipe],
                f'published GNT lost the original {patch_recipe} patch layout')
    source = words(entry[12], 64)
    require(source[0] == 0x47565301 and source[22] == patch_count and
            source[32:37] == (1, 0, patches_per_instance, 0, instances),
            'published GVS lost the original patch slice')
    if row.get('fullInputPatch'):
        components = tuple(component << 2 for component in range(4))
        components += tuple((component << 2) | 1 for component in range(4, 64))
        require(source[40:42] == (32, 64) and words(entry[12] + 256, 64) == components,
                'published GVS lost the full original VS to TCS input layout')
    draw = words(source[24], 512)
    attribute_capacity = row.get('attributeCapacity', False)
    gallium_inputs = row.get('galliumInputs', False)
    patch_endpoints = 'patchEndpoint' in row
    input_vertices = 32 if patch_endpoints else 2
    index_size = row.get('indexBytes', 1)
    index_type, index_format = {0: (None, 0), 1: ('B', 1), 2: ('H', 2), 4: ('I', 3)}[index_size]
    last_vertex = last_patch_vertex(input_vertices, index_size)
    first_vertex = 254 if index_size else PATCH_ARRAY_FIRST_VERTEX
    second_vertex = 2 if index_size else first_vertex + 1
    if not index_size:
        first_index = 0
    elif gallium_inputs:
        first_index, index_offset = 0, 3 * index_size
        index_bytes = struct.pack(f'<{input_vertices}{index_type}', 255, *range(3, input_vertices + 1),
                                  last_vertex + 1)
    else:
        first_index, index_bytes, index_offset = 1, bytes((4, 255, 3, 0)), 2
    draw_count = input_vertices * patches_per_instance + int(not index_size)
    if two_patches:
        require(ordinary and gallium_inputs and patch_endpoints and index_size == 1,
                'invalid ordinary two-patch source')
        index_bytes += bytes((2, *range(3, input_vertices + 1), last_vertex + 2))
        require(words(draw[306] + 16, 4) == (bits(0.25), bits(center), 0, bits(1.0)) and
                words(draw[306] + (last_vertex + 1) * 16, 4) == (0x3f000033, bits(-0.75), 0, bits(1.0)),
                'published GND changed distinct second-patch endpoints')
    require(draw[0] == 0x474e4401 and draw[180:182] == (7, 0xffffffff if index_size else 0) and
            draw[307] == divisor and draw[310:313] == (16, draw_count, first_index) and
            draw[313] == (0 if index_size else first_vertex) and draw[317] == index_format and
            draw[325:328] == (instances, 0, 0x82 if bounded_draw else 2), 'published GND lost its original PATCHES draw')
    if index_size:
        require(read(draw[322], len(index_bytes)) == index_bytes and
                physical(memory, satp, draw[322], len(index_bytes), 3) % 4096 == index_offset,
                'published GND changed the original indices')
    else:
        require(not draw[322] and all(read(draw[306] + vertex * 16, 16) == b'\xa5' * 16
                                     for vertex in (0, first_vertex - 1, last_vertex + 1, last_vertex + 2)),
                'array draw published an index pointer or changed the position guards')
    require(read(draw[306] + first_vertex * 16, 16) == struct.pack('<4f', center, center, 0, 1) and
            read(draw[306] + second_vertex * 16, 16) == struct.pack('<4f', -0.75, -0.75, 0, 1),
            'published GND changed the original vertex positions')
    if patch_endpoints:
        vertices = tuple(word for x in range(0x3f00001a, 0x3f000038)
                         for word in (x, bits(-0.75), 0, bits(1.0)))
        require(gallium_inputs and source[40] == input_vertices and
                words(draw[306] + (second_vertex + 1) * 16, len(vertices) - 4) == vertices[:-4] and
                words(draw[306] + last_vertex * 16, 4) == vertices[-4:],
                'published GVS changed the full original input patch')
        if index_size in (2, 4):
            require(words(draw[306] + input_vertices * 16, 4) == (0xa5a5a5a5,) * 4,
                    'truncated original index would still see a valid patch payload')
    if instance_divisor:
        positions = (-0.375, -0.375, 0, 1, 0.125, -0.375, 0, 1, 0.625, -0.375, 0, 1)
        require(read(draw[306] + 7 * 16, 48) == struct.pack('<12f', *positions),
                'published GND changed the original base-instance attribute rows')
    if instanced_patches:
        base = draw[298]
        require(two_patches and draw[35] == 2 and base and draw[299] == 2 and draw[302] == 16 and
                draw[36:54] == (15, 4, 0, 0, 0, 0, 1, 0, 0, 14, 4, 0, 0, 0, 0, 1, 0, 0) and
                words(base + 7 * 16, 8) == (0, 0, 0, 0, 0, bits(0.5), 0, 0),
                'published GND changed the original divisor, bindings or base-instance rows')
    if attribute_capacity:
        require(draw[35] == WIDE_ATTRIBUTES and draw[36:45] == (15, 4, 0, 0, 0, 0, 1, 0, 0),
                'published GND changed the attribute count or original position attribute')
        if varying_capacity:
            base = draw[185]
            require(ordinary and index_size == 1 and not patch_endpoints,
                    'the aliased binding fixture requires the ordinary byte-indexed patch')
            allocation_bytes = 256 * ATTRIBUTE_ROW_BYTES
            original = physical(memory, satp, base, allocation_bytes, 3)
        else:
            base = draw[298]
            require(base and not draw[299] and draw[302] == ATTRIBUTE_ROW_BYTES,
                    'published GND changed the interleaved attribute binding')
        for slot in range(1, WIDE_ATTRIBUTES):
            descriptor = 36 + slot * 9
            binding = slot - 1 if varying_capacity else 14
            offset = 0 if varying_capacity else (slot - 1) * 16
            require(draw[descriptor:descriptor + 9] == (binding, 4, 0, 0, 0, 0, 1, 1, offset),
                    f'published GND changed original attribute slot {slot}')
            if varying_capacity:
                # GND1 reserves one word before binding 1's allocation limit.
                location = 185 if binding == 0 else 186 + 8 * binding
                allocation_word = location - (4 if binding == 1 else 3)
                binding_base = draw[location]
                bytes_remaining = allocation_bytes - 16 * binding
                limit = binding_base + bytes_remaining
                require(draw[allocation_word] == (binding_base & ~63) and draw[location - 2:location] == (limit, 0) and
                        draw[location:location + 5] == (binding_base, 0, limit, 0, ATTRIBUTE_ROW_BYTES) and
                        physical(memory, satp, binding_base, bytes_remaining, 3) == original + 16 * binding,
                        f'published GND changed the bounds or read-only alias for vertex binding {binding}')
        vertices = (first_vertex, *range(second_vertex, second_vertex + input_vertices - 2), last_vertex
                    ) if patch_endpoints else (second_vertex, first_vertex)
        for vertex in vertices:
            values = tuple(word for attribute in vertex_attribute_row(vertex, full_patch=patch_endpoints)
                           for word in attribute)
            require(words(base + vertex * ATTRIBUTE_ROW_BYTES, len(values)) == values,
                    f'published GND changed the original attributes for vertex {vertex}')
        if index_size != 1:
            guard_vertex = input_vertices if index_size else 0
            require(read(base + guard_vertex * ATTRIBUTE_ROW_BYTES, ATTRIBUTE_ROW_BYTES) ==
                    bytes([0xa5]) * ATTRIBUTE_ROW_BYTES,
                    'truncated index could still access original auxiliary data')
    directory = words(job[37], 16)
    require(directory[:8] == (0x47474100 + attachment_version, 1088, attachment_version, 1024, 1, *identity),
            'published GGA directory changed')
    geometry = words(job[37] + 64, 256)
    require(geometry[:8] == (0, 0, domain, 0, *identity, 0), 'wrong geometry attachment for original invocation')
    fragment_line = None
    if attachmentless or indexed_blend or advanced_blend or row.get('ordinaryGsDraw', False):
        require(not any(geometry[181:211]) and not any(geometry[226:256]),
                'original untextured fixture acquired unexpected stage texture bindings')
    elif attachment_version == 2:
        fragment_line = checked_texture_graph(memory, satp, identity, geometry, words, row, bounded_draw=bounded_draw)
    gng = words(geometry[12], 256)
    triangle_output = 'depth' in row or row.get('jointSampleInputs', False)
    output_topology = 2 if triangle_output else int(row.get('wideRasterShape') == 'line')
    output_vertices = 3 if triangle_output else 2
    require(gng[:6] == (0x474e4701, 1024, 1, *identity) and
            gng[6:10] == (1 if point else 3 if domain else 2, 1, output_topology, output_vertices) and
            gng[14:16] == (16, 1) and gng[23] == 2, 'published GS program changed topology or uniform ABI')
    if varying_capacity:
        sources = [(1, component) for component in range(60)] + [(0, 0)] * 4
        sources += [(1, component) for component in range(60, 64)]
        require(gng[10:13] == (8, 64, 0) and gng[25:27] == (0xffffffff, 0xf0ffffff) and
                tuple(zip(gng[96:232:2], gng[97:232:2])) == tuple(sources),
                'linked GS/FS interface lost a flat component, position word or the location 14 gap')
    frame = words(job[21], 512)
    sample_mode = row.get('attachmentlessSampleMode', 2 if pixel_mask else 0)
    tile_log2 = 4 if attachmentless or advanced_blend else 3
    require(frame[0] == 0x474e4601 and frame[64:67] == (4, 4, tile_log2) and
            frame[110] == sample_mode and frame[299] == 2,
            'published frame changed the original viewport or layout')
    if attachmentless:
        require(not any(frame[word] for word in (73, 82, 91, 100, 117, 122)),
                'attachmentless frame enabled a color, depth or stencil image')
        require(not any(frame[210 + 12 * index] for index in range(6)),
                'attachmentless frame bound an image store address')
    state = words(frame[292], 128)
    fragment_abi = 7 if row.get('jointSampleInputs', False) else (10 if pixel_mask or abi10_profile else 5)
    require(state[0] == 0x47465301 and state[56] == fragment_abi and
            state[39] == sample_mode and state[118] == 1, 'published GFS lost its GS-linked ABI or sample mode')
    if row.get('jointSampleInputs') == 'minimum':
        require(state[117] == 0, 'forced sample interpolation unexpectedly queried pixel-center inputs')
    elif row.get('jointSampleInputs'):
        fragment_words = struct.unpack(f'<{len(code[4]) // 4}I', code[4])
        selectors = {(word >> 12) & 7 for word in fragment_words if word & 0x7f == 0x2b and word >> 26 == 34}
        require(state[117] == 1 and {0, 2, 3} <= selectors,
                'original fragment GEM or protected GFS lost the center, sample or offset query')
    if indexed_blend:
        verify_indexed_blend_state(frame, state, signed=indexed_blend == 'signed')
    if advanced_blend:
        format_id = 3 if 'jointDither' in row else 8 if row['advancedSrgb'] else 35
        tests_version = (3 if row.get('jointDither') else 1) + int(row.get('jointAlphaToCoverage', False))
        require(state[93] == tests_version, 'wrong protected joint dither or alpha-to-coverage state')
        control = 1 | 15 << 23 | 1 << 27 | ADVANCED_BLEND_EQUATIONS.index(advanced_blend) << 28
        require((state[94], state[27], state[30], state[32]) == (3, 3, 1, 0) and
                state[8:12] == (control, 0, 0, 0), 'protected GFS lost the original advanced blend equation')
        require(frame[68] == 15 and frame[73:75] == (1, format_id) and not any(frame[i] for i in (82, 91, 100)),
                'protected advanced blend frame lost the original target')
    if depth_image := row.get('depth'):
        require(frame[117:119] == (4, 0) and state[82:85] == (1, 0, 1),
                'published GNF or GFS changed the original D24S8 load or depth test')
        require(frame[259:261] == (4, 4) and frame[263:267] == (1, ORDINARY_DEPTH_PITCH, 1, 1) and
                physical(memory, satp, frame[258], depth_image['imageBytes'], 7) == depth_image['allocation'],
                'published depth view differs from the original D24S8 GEM')
    roots = (draw[507], sequence[500], sequence[505], gng[24], state[119])
    pcs = (draw[342], sequence[210], sequence[233 if domain else 232], gng[16], state[54])
    require(all(roots) and len(set(roots)) == len(set(pcs)) == 5 and len(code) == 5,
            'missing distinct private code and uniform roots')
    for name, pc, expected in zip(NAMES, pcs, code):
        require(pc and not pc & 3 and len(expected) % 4 == 0 and 4 <= len(expected) <= 2048,
                f'invalid {name} code extent')
        require(read(pc, len(expected), 11) == expected, f'private RX code differs from original {name} GEM')
    uniform_lines = uniform_graph(read, roots, identity, bounded_draw=bounded_draw,
                                  short_uniforms=row.get("shortUniforms", False),
                                  rebound=row.get('uniformRebound', False),
                                  upper_geometry_bindings='uniformRebound' in row and domain == 2,
                                  low_tes_endpoint=row.get('patchEndpoint') == 'low',
                                  level_index=DYNAMIC_LEVEL_MODES.get(tessellation_mode))
    pitch = ORDINARY_MASK_PITCH if ordinary else PIXEL_MASK_PITCH if pixel_mask else FRAME_PITCH
    for i, image in enumerate(row['images']):
        offset = 210 + 12 * i
        address = frame[offset]
        image_pitch = IMAGE_WIDTH * 4 * INDEXED_BLEND_SAMPLE_BYTES[i] if indexed_blend else pitch
        if advanced_blend and (row['advancedSrgb'] or 'jointDither' in row):
            image_pitch = IMAGE_WIDTH * 4 * 4
        require(frame[offset + 1:offset + 3] == (4, 4) and
                frame[offset + 6:offset + 9] == (image_pitch, 1, 1) and
                physical(memory, satp, address, image_pitch * IMAGE_HEIGHT, 7) ==
                image['allocation'] + image['imageOffset'],
                'actual frame store is outside its original Mesa image view')
    # Each stage reads defaults[255].w and block11.data[1023].w.
    physical_lines = {name: {kind: physical(memory, satp, address, 64, 3)
                             for kind, address in uniform_lines[stage].items()}
                      for name, (stage, _) in UNIFORM_TARGETS.items()}
    if row.get('stagePrecision'):
        # The precision operand comes from defaults[0].x. Translate the
        # first line of the validated 4096-byte view independently.
        last = uniform_lines[UNIFORM_TARGETS['fs'][0]]['default']
        physical_lines['fs']['precision'] = physical(memory, satp, last + 64 - 4096, 64, 3)
    if fragment_line is not None:
        physical_lines['fs']['volume' if row.get('volumeTextures') else 'compressed'] = fragment_line
    if row.get('pairedRecovery'):
        # Use the last original indexed vertex. The input graph above verified
        # all 32 positions and the signed base vertex in the captured draw.
        last_vertex = index_bytes[-1] - 1
        position_line = (draw[306] + 16 * last_vertex) & ~63
        physical_lines['vs']['position'] = physical(memory, satp, position_line, 64, 3)
    return physical_lines, uniform_lines[UNIFORM_TARGETS['tes'][0]]['default']


def observe_context_mapping(mappings, context, regs, tes_read, tes_physical):
    satp = regs[0x14c]
    asid, root = satp >> 22 & 0x1ff, satp & 0x3fffff
    require(satp == regs[0x150] and satp >> 31 == 1 and asid and root,
            'geometry context lacks matching enabled Sv32 roots')
    if context in mappings:
        require(satp == mappings[context][0], 'geometry context changed its Sv32 root or ASID on reuse')
        return
    for previous, previous_read, previous_physical in mappings.values():
        require(asid != (previous >> 22 & 0x1ff) and root != (previous & 0x3fffff),
                'geometry contexts share a Sv32 root or ASID')
        require(tes_read == previous_read and tes_physical != previous_physical,
                'the first draws must map the same TES default read VA to distinct physical lines')
    mappings[context] = satp, tes_read, tes_physical


def verify_patch_variant_code(original, observed, variant):
    if variant == 'low':
        require(observed == original, 'the TES selector changed protected shader code')
    else:
        require(variant == 'mutation' and observed[:2] == original[:2] and observed[3:] == original[3:] and
                observed[2] != original[2], 'the TES source mutation must change only the TES executable')


def patch_channels(recipe, endpoint=None, *, pixel_mask=False, attribute_capacity=False,
                   inner_level=1.0, second_patch=False, index_size=1, selected_levels=None,
                   instance_id=None, full_input_patch=False, first_patch_word=100):
    low = endpoint == 'low'

    def uniform_signature(stage):
        first_default = uniform_default_word(stage, 0, False, low_tes_endpoint=low)
        last_default = uniform_default_word(stage, 1023, False)
        first_ubo_words = (0x13579bdf + (1 + binding * (16448 // 4)) * 33 for binding in BINDINGS[stage])
        return functools.reduce(operator.xor, first_ubo_words, first_default ^ last_default)

    vertex = 0 if low else 31
    vertex_payload = STAGE_SUMS[0]
    control_signature = uniform_signature(1)
    if full_input_patch:
        vertex_payload = uniform_signature(0)
        control_signature = (control_signature + 14 * vertex_payload) & 0xffffffff
    if attribute_capacity:
        last_vertex = last_patch_vertex(32, index_size) if endpoint else 254
        vertex_payload = fold_vertex_attributes(vertex_payload, last_vertex, full_patch=bool(endpoint))
    if endpoint:
        vertex_payload ^= 0x3f000033 if second_patch else 0x3f000037
    if instance_id is not None:
        vertex_id = last_patch_vertex(32, index_size) + int(second_patch)
        vertex_payload ^= vertex_id ^ (instance_id << 6)
    last_d = 0x3f840000 + vertex + ((control_signature ^ vertex_payload) & 0xff)
    # Only the a column moves between its endpoints. Default word one
    # selects column three of the other arrays for either selected vertex.
    a = (0x3f800020 if low else 0x3f800080) + vertex
    b, c = 0x3f810040 + vertex, 0x3f820040 + vertex
    common = functools.reduce(operator.xor, (
        a, b, c, 0 if endpoint else 0x3f800020,
        uniform_signature(2), STAGE_SUMS[3], STAGE_SUMS[4],
    ))
    if second_patch:
        common ^= 1
    if not pixel_mask:
        common ^= bits(0.75) ^ bits(0.25)
    words = (first_patch_word, 0, 0, 227 if low else 903) if recipe == 'mixed' else (0,) * 4
    channels = [common ^ (last_d + channel) ^ extra for channel, extra in enumerate(words)]
    if endpoint is not None:
        if selected_levels is not None:
            outer, inner = selected_levels
            channels[1] ^= bits(outer)
            if inner is not None:
                channels[3] ^= bits(inner)
        elif recipe == 'full':
            channels[1] ^= bits(1.0)
            channels[3] ^= bits(inner_level)
        if endpoint == 'mutation':
            channels[2] ^= TES_MUTATION_XOR
    return tuple(channels)


def uniform_stage_sums(rebound, upper_geometry_bindings, *, short_uniforms=False):
    windows = REBOUND_WINDOWS if rebound else {}
    sums = []
    for index, reflected in enumerate(uniform_bindings(upper_geometry_bindings)):
        fold = uniform_default_word(index, 0, rebound) ^ uniform_default_word(index, 1023, rebound)
        for binding in sorted(reflected):
            window = windows.get(binding, binding)
            last = 0 if short_uniforms and binding == max(reflected) else uniform_ubo_word(window, 4095)
            fold = ((fold * 33) ^ uniform_ubo_word(window, 0) ^ last) & 0xffffffff
        sums.append(fold)
    return sums


def tessellation_coordinate_words(domain, mode):
    if mode in (None, BOUNDING_BOX_MODE) or mode in DYNAMIC_LEVEL_MODES or mode in AMPLIFICATION_LEVELS:
        return ()
    if domain == 0:
        scale = 1 << 24
        words = [bits(round(coordinate * scale) / scale) for coordinate in ISOLINE_EDGE_COORDINATES[mode]]
        return tuple((0, 0, left, right) for left, right in zip(words, words if mode == 'point' else words[1:]))
    if mode not in ORDERED_COORDINATE_MODES:
        return ()
    winding, axis = ORDERED_COORDINATE_MODES[mode]
    component = 'xyz'.index(axis)
    points = mode in POINT_COORDINATE_MODES
    if mode in FRACTIONAL_ODD_COORDINATE_MODES:
        scale = 1 << 24
        near = round(Fraction(scale, 10)) / scale
        far = 1 - near
        if domain == 1:
            # A side of the inner triangle is inset by 2/9 of the
            # barycentric range, from the perpendicular projection of 1/3.
            inset = round(Fraction(scale * 2, 9)) / scale
            apex = 1 - 2 * inset
            a, b, c = (1, 0, 0), (0, 1, 0), (0, 0, 1)
            outer = ((a, b), (b, c), (c, (near, 0, far), (far, 0, near), a))
            inner = ((apex, inset, inset), (inset, apex, inset), (inset, inset, apex))
            core = (inner,)
        else:
            low = round(Fraction(scale, 3)) / scale
            high = 1 - low
            a, b, c, d = (0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)
            outer = ((a, (near, 0, 0), (far, 0, 0), b), (b, c), (c, d), (d, a))
            inner = ((low, low, 0), (high, low, 0), (high, high, 0), (low, high, 0))
            core = ((inner[0], inner[1], inner[3]), (inner[1], inner[2], inner[3]))
        # A side's single inner segment closes the strip after its last
        # outer segment. The square's two interior triangles precede its strips.
        strips = []
        for index, side in enumerate(outer):
            start, end = inner[index], inner[(index + 1) % len(inner)]
            strips.extend((a, b, start) for a, b in zip(side, side[1:]))
            strips.append((side[-1], end, start))
        triangles = tuple(strips) + core if domain == 1 else core + tuple(strips)
    elif mode in FRACTIONAL_EVEN_COORDINATE_MODES:
        # Level 2.25 produces four segments with two outer gaps of 1/18.
        # All other edges clamp to level two, and the interior is one point.
        scale = 1 << 24
        near = round(Fraction(scale, 18)) / scale
        far = 1 - near
        if domain == 1:
            center = (round(Fraction(scale, 3)) / scale,) * 3
            boundary = ((1, 0, 0), (0.5, 0.5, 0), (0, 1, 0), (0, 0.5, 0.5),
                        (0, 0, 1), (near, 0, far), (0.5, 0, 0.5), (far, 0, near), (1, 0, 0))
        else:
            center = (0.5, 0.5, 0)
            boundary = ((0, 0, 0), (near, 0, 0), (0.5, 0, 0), (far, 0, 0), (1, 0, 0),
                        (1, 0.5, 0), (1, 1, 0), (0.5, 1, 0), (0, 1, 0), (0, 0.5, 0), (0, 0, 0))
        triangles = tuple((start, end, center) for start, end in zip(boundary, boundary[1:]))
    elif mode in TRIANGLE_FAN_MODES or (points and domain == 1):
        # Outer level 1 splits the v=0 edge; the promoted inner level
        # contributes one barycentric center, shared by all four triangles.
        a, b, c, midpoint = (1, 0, 0), (0, 1, 0), (0, 0, 1), (0.5, 0, 0.5)
        scale = 1 << 24
        center = (round(Fraction(scale, 3)) / scale,) * 3
        boundary = (a, b, c, midpoint, a)
        triangles = tuple((start, end, center) for start, end in zip(boundary, boundary[1:]))
    elif mode in QUAD_FAN_MODES or points:
        # Outer level 1 splits the bottom edge. Each boundary segment
        # connects to the center of the unit square.
        a, b, c, d = (0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)
        midpoint, center = (0.5, 0, 0), (0.5, 0.5, 0)
        boundary = (a, midpoint, b, c, d, a)
        triangles = tuple((start, end, center) for start, end in zip(boundary, boundary[1:]))
    elif domain == 1:
        triangles = (((1, 0, 0), (0, 1, 0), (0, 0, 1)),)
    else:
        # The unit square is split along its lower-left to upper-right diagonal.
        a, b, c, d = (0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)
        triangles = ((a, b, c), (a, c, d))
    if points:
        # Point output walks the directed boundary and then visits the
        # interior once, independently of the triangle winding qualifier.
        return tuple((bits(vertex[component]), 0, 0, 0) for vertex in (*boundary[:-1], center))
    if winding == 'cw':
        triangles = tuple((a, c, b) for a, b, c in triangles)
    return tuple(tuple(bits(vertex[component]) for vertex in triangle) + (0,)
                 for triangle in triangles)


def texture_program_outputs(program, stage, functions):
    # The GS uses scalar texture instructions. VS, TCS, TES and FS use vector texture instructions.
    require(0 < len(program) <= 2048 and len(program) % 4 == 0, 'invalid original texture program size')
    opcode, function_shift = (0x0b, 25) if stage == 3 else (0x2b, 26)
    return [(word >> function_shift, (word >> 12) & 7) for word, in struct.iter_unpack('<I', program)
            if word & 0x7f == opcode and word >> function_shift in functions]


def verify_stage_precision_programs(code):
    require(len(code) == 5, 'missing linked precision shader')
    for stage, program in enumerate(code):
        require(0 < len(program) <= 2048 and not len(program) % 4, 'invalid precision shader length')
        words = [word for word, in struct.iter_unpack('<I', program)]
        if stage == 3:
            # The GS runs scalar F instructions in round-to-nearest-even mode.
            fused = [word for word in words if word & 0x0600707f == 0x43]
            mul, add = 0x10000053, 0x00000053
        else:
            fused = [word for word in words if word & 0xfe00707f == 0xb2001057]
            mul, add = 0x92001057, 0x02001057
        ops = [word & 0xfe00707f for word in words]
        require(len(fused) == 1 and mul in ops and add in ops[ops.index(mul) + 1:],
                f'stage {stage} lost fused or separately rounded FP32 arithmetic')


def stage_precision_words(attachment):
    # The first four stages contribute to distinct channels on every MRT.
    # The FS adds its residual only to red on MRT2.
    channels = [0] * 4
    for stage in range(5 if attachment == 2 else 4):
        require(uniform_default_word(stage, 0, False) & 15 == 0, 'unexpected precision operand seed')
        d = Fraction(2 * stage + 1, 1 << 23)
        sign = -1 if stage & 1 else 1
        product = sign * (1 + d) * (1 - d)
        require(abs(product - sign) < Fraction(1, 1 << 25), 'separate product must round to unit magnitude')
        channels[stage % 4] ^= bits(product - sign)
    return tuple(channels)


def verify_gather_programs(code):
    require(len(code) == 5, 'incomplete linked gather program set')
    for stage, program in enumerate(code):
        require(texture_program_outputs(program, stage, (28,)) == [(28, tap) for tap in range(4)],
                'original shader did not emit the four native gather taps')


def verify_texture_control(program, stage, function, control):
    words = [word for word, in struct.iter_unpack('<I', program)]
    opcode, shift = (0x0b, 25) if stage == 3 else (0x2b, 26)
    operation = next(i for i, word in enumerate(words) if word & 0x7f == opcode and word >> shift == function)
    setup = words[max(0, operation - 4):operation]
    if stage == 3:
        valid = (control << 20 | 27 << 7 | 0x13) in setup
    else:
        # Vector emitters can splat a signed five-bit immediate or copy x10 into v27.
        immediate = 0x5e003dd7 | control << 15
        scalar_load = control << 20 | 10 << 7 | 0x13
        valid = (control < 16 and immediate in setup) or (scalar_load, 0x5e054dd7) in zip(setup, setup[1:])
    require(valid, f'original stage {stage} texture function {function} lost comparison or sampling mode')


def verify_projective_programs(code, *, volume=False, shadow=False):
    require(len(code) == 5, 'incomplete linked projective program set')
    expected = [(4, channel) for channel in range(1 if shadow else 4)]
    for stage, program in enumerate(code):
        operations = texture_program_outputs(program, stage, (4, 5, 28, 29))
        require(operations == expected,
                f'original stage {stage} lost its checked projective sample')
        if volume and stage == 3:
            require((6, 2) in texture_program_outputs(program, stage, (6,)),
                    'original geometry shader lost its 3D mip depth query')
        if volume in ('offset', 'gradient'):
            # Projection precedes the signed texel displacement. Validate
            # the scalar GS and four vector programs independently of the
            # final texel, which can alias under repeat or mirrored repeat.
            captures = texture_program_outputs(program, stage, (3, 4))
            require(captures == [(3, i) for i in range(8)] + expected,
                    f'original stage {stage} did not capture a complete 3D sample')
            words = [word for word, in struct.iter_unpack('<I', program)]
            opcode, shift = (0x0b, 25) if stage == 3 else (0x2b, 26)
            pair = next(i for i, w in enumerate(words) if w & 127 == opcode and
                        w >> shift == 3 and w >> 12 & 7 == 6)
            # For gradients, dR/dy stays in v26 alongside the packed
            # offset in v27. Other modes load the offset into x26 or v26.
            gradient = volume == 'gradient' and stage in (0, 4)
            if gradient:
                valid = (words[pair - 2:pair] == [0x21f00513, 0x5e054dd7] and
                         words[pair] >> 15 & 0x3ff == (27 << 5 | 26))
            else:
                setup = [0x21f00d13] if stage == 3 else [0x21f00513, 0x5e054d57]
                valid = words[pair - 2 - len(setup):pair - 2] == setup and words[pair] >> 20 & 31 == 26
            require(valid, f'original stage {stage} lost the signed 3D offsets')
            verify_texture_control(program, stage, 4, 2 if gradient else 1)
        if shadow:
            verify_texture_control(program, stage, 4, 4)
        divider = 0x18000053 if stage == 3 else 0x82001057
        divisions = sum((word & 0xfe00707f) == divider for word, in struct.iter_unpack('<I', program))
        require(divisions == 1, f'original stage {stage} did not compute its runtime reciprocal')


def verify_compressed_programs(code):
    require(len(code) == 5, 'incomplete linked compressed texture program set')
    for stage, program in enumerate(code):
        function = 5 if stage == 2 else 4
        expected = [(function, component) for component in range(4)]
        if stage == 3:
            expected.extend(((6, 0), (6, 1)))
        require(texture_program_outputs(program, stage, (4, 5, 6, 28, 29)) == expected,
                f'original shader emitted the wrong compressed texture operations for stage {stage}')


def verify_shadow_gather_programs(code, domain):
    require(len(code) == 5 and domain in range(3), 'incomplete linked shadow gather program set')
    gather_control = (12, 20, 4)[domain]
    for stage, program in enumerate(code):
        expected = [(4, 0), *((28, tap) for tap in range(4))]
        if stage == 3:
            expected.extend((6, c) for c in range(3 if domain else 2))
        require(sorted(texture_program_outputs(program, stage, (4, 5, 6, 28, 29))) == sorted(expected),
                f'original shadow sampling emitted the wrong operations for stage {stage}')
        sample_control = 5 if domain == 0 and stage != 4 else 4
        for function, control in ((28, gather_control), (4, sample_control)):
            verify_texture_control(program, stage, function, control)


def verify_layered_programs(code, domain):
    require(len(code) == 5 and domain in range(3), 'incomplete linked layered texture program set')
    for stage, program in enumerate(code):
        function = 5 if domain == 1 else (28 if stage in (0, 2) else 4)
        expected = [(function, c) for c in range(4)]
        if stage == 3:
            expected.extend((6, c) for c in range(3))
        require(texture_program_outputs(program, stage, (4, 5, 6, 28)) == expected,
                f'original texture program emitted the wrong layered operations for stage {stage}')


def verify_texture_extent_programs(code, domain, *, volume=False):
    require(len(code) == 5 and domain in range(3), 'incomplete maximum texture program set')
    for stage, program in enumerate(code):
        fetch = stage in (0, 2) if volume else domain == 1
        function = 5 if fetch else 4
        expected = [(function, component) for component in range(4)]
        if stage == 3:
            expected.extend((6, component) for component in range(3 if domain == 1 else 2))
        require(texture_program_outputs(program, stage, (4, 5, 6, 28, 29)) == expected,
                f'original stage {stage} changed its maximum texture operations')


def verify_multisample_programs(code, domain):
    require(len(code) == 5 and domain in range(3), 'incomplete linked multisample texture program set')
    for stage, program in enumerate(code):
        expected = [(29, c) for c in range(4)]
        if stage == 3:
            expected.extend((6, c) for c in range(3 if domain else 2))
        require(texture_program_outputs(program, stage, (4, 5, 6, 28, 29)) == expected,
                f'original texture program emitted the wrong multisample operations for stage {stage}')


def verify_border_programs(code, domain):
    require(len(code) == 5 and domain in range(3), 'incomplete linked border texture program set')
    for stage, program in enumerate(code):
        function = 28 if domain == 1 and stage in (0, 2) else 4
        expected = [(function, component) for component in range(4)]
        if stage == 3:
            expected.extend((6, component) for component in range(2))
        require(texture_program_outputs(program, stage, (4, 5, 6, 28, 29)) == expected,
                f'original texture program emitted the wrong border operations for stage {stage}')


def verify_sampler_array_programs(code):
    require(len(code) == 5, 'incomplete linked sampler array program set')
    for stage, program in enumerate(code):
        function = 5 if stage in (0, 2) else 4
        expected = [(62, 0), *((function, component) for component in range(4))]
        if stage == 3:
            expected.extend(((62, 0), (6, 0), (6, 1)))
        require(texture_program_outputs(program, stage, (4, 5, 6, 28, 29, 62)) == expected,
                f'original texture program skipped array selection for stage {stage}')


def gather_texel_value(domain, stage, tap, channel):
    footprint = ((0, 1), (1, 1), (1, 0), (0, 0))
    if domain == 2:
        # Each constant offset supplies its own footprint's lower-left texel.
        dx, dy = ((-8, 7), (2, -3), (3, 2), (7, -8))[tap]
    else:
        dx, dy = footprint[tap]
        if domain == 1:
            # The original default uniform's low two bits select the shared X offset of three.
            dx, dy = dx + 3, dy - 1
    x, y = (1 + dx) % 4, (1 + dy) % 4
    byte = channel + 3 * (4 * y + x) + stage
    return bits(byte / 255)


def shadow_depth_passes(domain, stage, x, y):
    plane = (0, 1, 10)[domain]
    depth = 0xc000 if stage == 4 or (x + 2 * y + stage + plane) & 2 else 0x4000
    return 0.5 < depth / 65535


def shadow_gather_value(domain, stage, tap):
    footprint = ((0, 1), (1, 1), (1, 0), (0, 0))
    if domain == 1:
        dx, dy = ((-8, 7), (2, -3), (3, 2), (7, -8))[tap]
    else:
        dx, dy = footprint[tap]
        if domain == 0:
            dx, dy = dx + 3, dy - 1
    x, y = (1 + dx) % 4, (1 + dy) % 4
    return bits(float(shadow_depth_passes(domain, stage, x, y)))


def shadow_lookup_signature(domain, stage, tap):
    # (0.5, 0.5) selects equal weights for the four central texels.
    count = sum(shadow_depth_passes(domain, stage, x, y) for y in (1, 2) for x in (1, 2))
    return shadow_gather_value(domain, stage, tap) ^ bits(count / 4)


def polygon_sample_depth(x, y, sample):
    if sample not in (0, 2) or not (1 <= x < 3 and 1 <= y < 3):
        return None
    sample_x = x + Fraction(1, 4)
    sample_y = y + Fraction(1 if sample == 0 else 3, 4)
    # The viewport maps the right triangle's legs to the interval [15/16, 47/16].
    if sample_x + sample_y >= Fraction(31, 8):
        return None
    slope = Fraction(1, 16)
    depth = Fraction(3, 8) + (sample_x - Fraction(15, 16)) * slope
    # The D24 implementation uses a minimum resolvable difference of 3 * 2^-25.
    depth += slope / 2 - 262144 * Fraction(3, 1 << 25)
    return depth if depth < POLYGON_CLEAR_DEPTH else None


def expected_polygon_depth(*, rendered=True):
    expected = bytearray([0xa5] * 4096)
    for y in range(IMAGE_HEIGHT):
        for x in range(IMAGE_WIDTH):
            for sample in range(4):
                updated = polygon_sample_depth(x, y, sample) if rendered else None
                depth = POLYGON_CLEAR_DEPTH if updated is None else updated
                packed = (POLYGON_STENCIL << 24) | round(depth * ((1 << 24) - 1))
                struct.pack_into('<I', expected, y * ORDINARY_DEPTH_PITCH + (4 * x + sample) * 4, packed)
    return bytes(expected)


def varying_capacity_color(attachment, vertex_signature):
    # The geometry stage forwards the last vec4 of each UBO and both endpoint
    # vec4s of its default array. The fragment groups rotate those components.
    members = [tuple(uniform_ubo_word(binding, word) for word in range(4092, 4096))
               for binding in range(36, 48)]
    members += [tuple(uniform_default_word(3, word, False) for word in range(first, first + 4))
                for first in (0, 1020)]
    group = ((0, 3, 7, 13), (1, 5, 8), (2, 6, 9), (4, 10, 11, 12))[attachment]
    channels = [functools.reduce(operator.xor, (members[i][(channel + i) % 4] for i in group))
                for channel in range(4)]
    if attachment == 3:
        gs_defaults = members[12][0] ^ members[13][3]
        forwarded = vertex_signature ^ STAGE_SUMS[1] ^ STAGE_SUMS[2] ^ gs_defaults
        channels = [channel ^ forwarded for channel in channels]
        fs_uniforms = (uniform_ubo_word(binding, 4095) for binding in range(60, 72))
        fs_defaults = uniform_default_word(4, 0, False) ^ uniform_default_word(4, 1023, False)
        channels[0] ^= functools.reduce(operator.xor, fs_uniforms, fs_defaults)
    return tuple(channels)


def expected_image(attachment, *, short_uniforms=False, vertex_xor=0, patch_recipe=None, instance_divisor=False,
                   pixel_mask=False, ordinary=False, rendered=True, attribute_capacity=False,
                   uniform_rebound=False, upper_geometry_bindings=False, patch_endpoint=None,
                   primitive_id=0, tessellation_domain=None, tessellation_mode=None, ordinary_two_patches=False,
                   instanced_patches=False, index_size=1, full_input_patch=False, checked_textures=False,
                   buffer_textures=False, gather_textures=False, layered_textures=False, multisample_textures=False,
                   border_textures=False, sampler_arrays=False, shadow_gather_textures=False,
                   compressed_textures=False, compressed_format_set=None, wide_raster_shape=None, polygon_offset=False,
                   projective_textures=False, volume_textures=False,
                   projective_shadow_textures=False, texture_extents=False, varying_capacity=False, stage_precision=False):
    expected = bytearray([0xa5] * 4096)
    sums = uniform_stage_sums(uniform_rebound, upper_geometry_bindings, short_uniforms=short_uniforms) if (
        short_uniforms or uniform_rebound or upper_geometry_bindings) else STAGE_SUMS
    signature = sums[0]
    if attribute_capacity:
        signature = fold_vertex_attributes(signature, 254)
    color = functools.reduce(operator.xor, sums[1:], signature ^ vertex_xor)
    if not pixel_mask:
        color ^= bits(0.75) ^ bits(0.25)
    inner_level = 3.0 if tessellation_mode in FRACTIONAL_ODD_COORDINATE_MODES else 1.0
    selected_levels = None
    if (index := DYNAMIC_LEVEL_MODES.get(tessellation_mode)) is not None:
        outer = (0.25, 0.5, 0.75, 0.875)[index]
        inner = (0.375, 0.625)[index & 1] if tessellation_domain == 2 else (
            0.375 if tessellation_domain == 1 else None)
        selected_levels = outer, inner
    if tessellation_mode in AMPLIFICATION_LEVELS and patch_recipe == 'full':
        level = float(AMPLIFICATION_LEVELS[tessellation_mode])
        selected_levels = level, level
    first_patch_word = bits(0.75) if tessellation_mode == BOUNDING_BOX_MODE else 100
    point = (patch_channels(patch_recipe, patch_endpoint, pixel_mask=pixel_mask,
                            attribute_capacity=attribute_capacity, inner_level=inner_level,
                            index_size=index_size, selected_levels=selected_levels,
                            full_input_patch=full_input_patch, first_patch_word=first_patch_word)
             if patch_recipe else (color,) * 4)
    if varying_capacity:
        point = varying_capacity_color(attachment, signature)
    if checked_textures and (not varying_capacity or attachment == 3):
        # TES fetch updates x, GS sample and size update y/z, and VS fetch updates w.
        if multisample_textures:
            require(tessellation_domain in range(3), 'multisample oracle requires the original three-domain recipe')
            last_sample = 3 if tessellation_domain == 2 else 1
            first_plane = last_sample + 1 if tessellation_domain else 0
            # At texel (2,1), the low bits of defaults[0] are x=0, y=3, z=2 and w=1.
            vs = 16 + 6 * first_plane + 5
            tes = 70 + 6 * (first_plane + (2 & last_sample)) + 5 + 5
            gs = 130 + 6 * (first_plane + 1) + 5 + 3
            fs = 70 + 6 * (first_plane + last_sample) + 5 + 1
            texture_values = (bits(tes / 255), bits(gs / 255), 2 if tessellation_domain else 3, bits(vs / 255))
            fragment_gather = bits(fs / 255)
        elif sampler_arrays:
            require(tessellation_domain in range(3), 'sampler array oracle requires the original three-domain recipe')
            # Original uniforms choose the last GS and FS array entries on isolines and quads.
            # The triangle code toggles each selection between the two endpoints.
            tes, gs, vs, fs, size = (255, 85, 255, 128, 2) if tessellation_domain == 1 else (96, 255, 128, 255, 1)
            texture_values = (bits(tes / 255), bits(gs / 255), size, bits(vs / 255))
            fragment_gather = bits(fs / 255)
        elif border_textures:
            require(tessellation_domain in range(3), 'border oracle requires the original three-domain recipe')
            if tessellation_domain == 1:
                # The VS gather selects the left border and the TES gather selects the interior.
                texture_values = (255, 133, 1, 16)
                fragment_gather = 255  # The unsigned green border color clamps to RGBA8UI.
            elif ordinary and tessellation_domain == 0:
                texture_values = (0, bits(0.37), 1, bits(65408.0))
                fragment_gather = 0
            else:
                # At s=0 on a 1-wide texture the linear footprint gives half weight to each side.
                normalized = [byte / 255 for byte in (64, 128, 191)]
                if tessellation_domain == 2:
                    normalized = [(1 + component) / 2 for component in normalized]
                red, green, blue = map(bits, normalized)
                texture_values = (green, blue, 1, red)
                fragment_gather = green
        elif texture_extents:
            require(tessellation_domain in range(3), 'texture extent needs its original draw domain')
            if texture_extents == 'volume':
                texture_values = (bits(64 / 255), bits(128 / 255), 256, bits(64 / 255))
                fragment_gather = bits(192 / 255)
            elif tessellation_domain == 1:
                texture_values = (133, 131, 256, 128)
                fragment_gather = 129
            else:
                texture_values = (bits(0.25), bits(0.5), 2048, bits(0.25))
                fragment_gather = bits(0.75)
        elif layered_textures:
            require(tessellation_domain in range(3), 'layered oracle requires the original three-domain recipe')
            if tessellation_domain == 1:
                # Fetch the stencil byte at x=1, y=0, layer=1.
                texture_values = (76, 60, 2, 36)
                fragment_gather = 44
            else:
                # Six faces per cube. The selected face is +Z in cube 0 or -X in cube 1.
                first = 4 * (4 if tessellation_domain == 0 else 7)
                last = first + 3
                texture_values = (bits((70 + last + 5) / 255), bits((130 + last + 3) / 255), 2,
                                  bits((16 + first) / 255))
                fragment_gather = bits((70 + last + 1) / 255)
        elif compressed_textures:
            mip = (1, 0, 1)[tessellation_domain]
            if compressed_format_set is not None:
                texture_values = (compressed_signature(5, mip, compressed_format_set),
                                  compressed_signature(3, mip, compressed_format_set), 17 >> mip,
                                  compressed_signature(0, mip, compressed_format_set))
                fragment_gather = compressed_signature(1, mip, compressed_format_set)
            else:
                # ASTC void extents, saturated signed EAC, and ETC2 individual-mode selector zero.
                texture_values = (bits(astc_linear((0xa0a0, 0x4040)[mip])), bits((1.0, -1.0)[mip]), 17 >> mip,
                                  bits(srgb_linear((0x20, 0x80)[mip])))
                fragment_gather = bits(srgb_linear(68 * mip + 2))
        elif volume_textures:
            # Both projected fixtures sample (1,1,3) before mirroring
            # slice 3 to 0 at mip 1. The offset case starts at (2,0,1).
            texture_values = (bits(87 / 255), bits(115 / 255), 2, bits(53 / 255))
            fragment_gather = bits(83 / 255)
        elif projective_shadow_textures:
            require(tessellation_domain in range(3), 'projective shadow oracle requires the ordinary three-domain recipe')
            # Projection compares 0.5 with the depth at one of three texel centers.
            x, y = ((1, 1), (2, 2), (3, 1))[tessellation_domain]
            tes, gs, vs, fs = (bits(float(bool((x + 2 * y + stage) & 2))) for stage in (5, 3, 0, 1))
            texture_values = (tes, gs, 4, vs)
            fragment_gather = fs
        elif projective_textures:
            require(tessellation_domain in range(3), 'projective oracle requires the ordinary three-domain recipe')
            ramp = 3 * (9, 4, 1)[tessellation_domain]
            texture_values = (bits((70 + ramp + 5) / 255), bits((130 + ramp + 3) / 255), 4,
                              bits((16 + ramp) / 255))
            fragment_gather = bits((70 + ramp + 1) / 255)
        elif gather_textures:
            require(tessellation_domain in range(3), 'gather oracle requires the original three-domain recipe')
            texture_values = (gather_texel_value(tessellation_domain, 5, 1, 70),
                              gather_texel_value(tessellation_domain, 3, 2, 130), 4,
                              gather_texel_value(tessellation_domain, 0, 3, 16))
            fragment_gather = gather_texel_value(tessellation_domain, 1, 3, 70)
        elif shadow_gather_textures:
            require(tessellation_domain in range(3), 'shadow gather oracle requires the original three-domain recipe')
            texture_values = (shadow_lookup_signature(tessellation_domain, 5, 1),
                              shadow_lookup_signature(tessellation_domain, 3, 2), 2 if tessellation_domain else 4,
                              shadow_lookup_signature(tessellation_domain, 0, 3))
            fragment_gather = shadow_lookup_signature(tessellation_domain, 1, 3)
        else:
            size = 2 if buffer_textures else 1
            texture_values = (bits(1.0), bits(1.0), size, bits(1.0))
            fragment_gather = bits(1.0)
        point = tuple(channel ^ texel for channel, texel in zip(point, texture_values))
        if attachment == 3:
            point = (point[0] ^ fragment_gather, *point[1:])
    if stage_precision:
        require(checked_textures and buffer_textures, 'precision image requires original buffer textures')
        point = tuple(channel ^ residual for channel, residual in zip(point, stage_precision_words(attachment)))
    # Each GS output covers the same pixel. The FS includes the forwarded
    # primitive ID, so the final samples must contain the last primitive's ID.
    point_x = (1, 2, 3) if instance_divisor else (POINT_X,)
    colors = {(x, POINT_Y): tuple(channel ^ primitive_id for channel in point) for x in point_x}
    if wide_raster_shape:
        # The three-pixel point and horizontal line both cover every sample inside the scissor.
        colors = {(x, y): colors[(POINT_X, POINT_Y)] for x in (1, 2) for y in (1, 2)}
    if polygon_offset:
        colors = {(1, y): colors[(POINT_X, POINT_Y)] for y in (1, 2)}
    if ordinary_two_patches:
        primitives = (1, 1, 2)[tessellation_domain]
        # Instance 1 overwrites instance 0. Instance 2 selects the next divisor row.
        rows = ((POINT_Y, 1), (POINT_Y + 1, 2)) if instanced_patches else ((POINT_Y, None),)
        colors = {}
        for y, instance_id in rows:
            for patch_index in range(2):
                shade = patch_channels(patch_recipe, patch_endpoint, pixel_mask=pixel_mask,
                                       second_patch=patch_index == 1, index_size=index_size,
                                       instance_id=instance_id)
                last_primitive = (patch_index + 1) * primitives - 1
                colors[POINT_X + patch_index, y] = tuple(word ^ last_primitive for word in shade)
    coordinate_words = tessellation_coordinate_words(tessellation_domain, tessellation_mode)
    if coordinate_words:
        pixels = ((1, 1), (2, 1), (1, 2), (2, 2))
        if tessellation_mode in FULL_COORDINATE_SCISSOR_MODES:
            pixels += ((1, 0), (2, 0), (1, 3), (2, 3), (0, 1), (3, 1), (0, 2), (3, 2))
        require(len(coordinate_words) <= len(pixels), 'coordinate oracle exceeds available pixels')
        colors = {pixel:
                  tuple(channel ^ index ^ word for channel, word in zip(point, words))
                  for index, (pixel, words) in enumerate(zip(pixels, coordinate_words))}
    samples = 4 if pixel_mask else 1
    pitch = ORDINARY_MASK_PITCH if ordinary else PIXEL_MASK_PITCH if pixel_mask else FRAME_PITCH
    offset = 0 if ordinary else IMAGE_OFFSET
    for y in range(IMAGE_HEIGHT):
        for x in range(IMAGE_WIDTH):
            for sample in range(samples):
                # The centered 4x point covers all samples before the shader applies mask 0b0101.
                shaded = rendered and (not pixel_mask or sample in (0, 2))
                if polygon_offset:
                    shaded = rendered and polygon_sample_depth(x, y, sample) is not None
                channels = colors.get((x, y), FRAME_CLEAR[attachment]) if shaded else FRAME_CLEAR[attachment]
                struct.pack_into('<4I', expected, offset + y * pitch + (x * samples + sample) * 16, *channels)
    return bytes(expected)


def verify_indexed_blend_state(frame, state, *, signed=False):
    buffers = (
        1 | 11 << 1 | 1 << 5 | 1 << 9 | 2 << 17 | 13 << 23,
        1 | 4 << 1 | 5 << 5 | 1 << 9 | 1 << 13 | 4 << 20 | 14 << 23,
        1 | 1 << 5 | 1 << 13 | 3 << 23,
        12 << 23,
    )
    formats = (*INDEXED_BLEND_FORMATS[:3], 25) if signed else INDEXED_BLEND_FORMATS
    require((state[94], state[27], state[30], state[32:36]) == (2, 2, 15, (0, 0, 1, 2 if signed else 1)) and
            state[8:12] == buffers and state[16:20] == tuple(bits(c) for c in INDEXED_BLEND_CONSTANT),
            'protected GFS lost the original indexed blend controls, constant or output types')
    require(frame[74:102:9] == formats and frame[68:96:9] == INDEXED_BLEND_MASKS,
            'protected frame lost the typed MRT formats or write masks')


def srgb_to_linear(byte):
    encoded = byte / 255
    return encoded / 12.92 if encoded <= 0.04045 else ((encoded + 0.055) / 1.055) ** 2.4


def linear_to_srgb(value):
    encoded = 12.92 * value if value <= 0.0031308 else 1.055 * value ** (1 / 2.4) - 0.055
    return round(255 * encoded)


def advanced_blend_clear(srgb, *, rgba8=False):
    rgb = (0.125, 0.25, 0.375)
    if rgba8:
        return bytes((27, 59, 95, 159))
    return (bytes((*map(linear_to_srgb, rgb), round(0.625 * 255))) if srgb else
            struct.pack('<4f', *rgb, 0.5))


def advanced_separable(mode, source, destination):
    x, y = source, destination
    match mode:
        case 'multiply':
            return x * y
        case 'screen':
            return x + y - x * y
        case 'overlay':
            return advanced_separable('hardlight', y, x)
        case 'darken':
            return min(x, y)
        case 'lighten':
            return max(x, y)
        case 'colordodge':
            return 0 if y == 0 else 1 if x == 1 else min(1, y / (1 - x))
        case 'colorburn':
            return 1 if y == 1 else 0 if x == 0 else 1 - min(1, (1 - y) / x)
        case 'hardlight':
            return 2 * x * y if x <= 0.5 else 1 - 2 * (1 - x) * (1 - y)
        case 'softlight':
            if x <= 0.5:
                return y - (1 - 2 * x) * y * (1 - y)
            curve = ((16 * y - 12) * y + 4) * y if y <= 0.25 else math.sqrt(y)
            return y + (2 * x - 1) * (curve - y)
        case 'difference':
            return abs(y - x)
        case 'exclusion':
            return x + y - 2 * x * y
    raise ValueError('unknown separable advanced blend equation')


def advanced_hsl(mode, source, destination):
    def luminosity(rgb):
        return sum(weight * value for weight, value in zip((0.3, 0.59, 0.11), rgb))

    def saturation(rgb):
        return max(rgb) - min(rgb)

    def set_saturation(rgb, amount):
        low, span = min(rgb), saturation(rgb)
        return tuple((value - low) * amount / span if span else 0 for value in rgb)

    match mode:
        case 'hsl_hue':
            base, luminance = set_saturation(source, saturation(destination)), luminosity(destination)
        case 'hsl_saturation':
            base, luminance = set_saturation(destination, saturation(source)), luminosity(destination)
        case 'hsl_color':
            base, luminance = source, luminosity(destination)
        case 'hsl_luminosity':
            base, luminance = destination, luminosity(source)
        case _:
            raise ValueError('unknown HSL blend equation')
    shift = luminance - luminosity(base)
    adjusted = tuple(value + shift for value in base)
    low, high = min(adjusted), max(adjusted)
    if low < 0:
        adjusted = tuple(luminance + (value - luminance) * luminance / (luminance - low) for value in adjusted)
    if high > 1:
        adjusted = tuple(luminance + (value - luminance) * (1 - luminance) / (high - luminance) for value in adjusted)
    return adjusted


def advanced_blend_sample(mode, srgb, destination=None, *, sample_location=None, minimum_samples=False, dither=None):
    signature = functools.reduce(operator.xor, STAGE_SUMS)
    red, = struct.unpack('<f', struct.pack('<I', 0x3e400000 | (signature & 7)))
    green, blue = 0.375, 0.0625
    if sample_location is not None:
        pixel_x, pixel_y, sample = sample_location
        # The triangle's varying is 1/8 at window x=1 and 3/8 at x=3.
        position_y = (1, 1, 3, 3)[sample] / 4
        if minimum_samples:
            position_x = (1, 3, 1, 3)[sample] / 4
            green = 0.125 + (pixel_x + position_x - 1) * 0.125 + (pixel_y + position_y - 1.125) * 0.0625
            blue = green * 0.5
        else:
            selected_x = (1, 3, 1, 3)[sample ^ 1] / 4
            center = 0.125 + (pixel_x - 0.5) * 0.125
            green = 0.125 + (pixel_x + selected_x - 1) * 0.125 + center * 0.125 + position_y * 0.0625
            blue = (center + (position_y - 0.5) * 0.125) * 0.5 + sample * 0.125
    source = (red, green, blue, 0.5)
    if destination is None:
        destination = advanced_blend_clear(srgb, rgba8=dither is not None)
    if dither is not None:
        require(type(dither) is bool and not srgb and sample_location is not None, 'invalid linear sample')
        destination = tuple(channel / 255 for channel in destination)
    else:
        destination = ((*map(srgb_to_linear, destination[:3]), destination[3] / 255)
                       if srgb else struct.unpack('<4f', destination))
    src_alpha, dst_alpha = source[3], destination[3]
    src_rgb = tuple(value / src_alpha for value in source[:3])
    dst_rgb = tuple(value / dst_alpha for value in destination[:3])
    rgb = (advanced_hsl(mode, src_rgb, dst_rgb) if mode.startswith('hsl_') else
           tuple(advanced_separable(mode, x, y) for x, y in zip(src_rgb, dst_rgb)))
    mixed = tuple(value * src_alpha * dst_alpha + x * (1 - dst_alpha) + y * (1 - src_alpha)
                  for value, x, y in zip(rgb, source, destination))
    alpha = src_alpha + dst_alpha - src_alpha * dst_alpha
    if dither is not None:
        # The four stored samples share the rank at the window coordinate.
        rank = ((0, 8, 2, 10), (12, 4, 14, 6), (3, 11, 1, 9), (15, 7, 13, 5))[pixel_y % 4][pixel_x % 4]
        levels = (max(0, min(1, c)) * 255 for c in (*mixed, alpha))
        return bytes(math.floor(c + (rank + 0.5) / 16) if dither else round(c) for c in levels)
    return bytes((*map(linear_to_srgb, mixed), round(alpha * 255))) if srgb else struct.pack('<4f', *mixed, alpha)


def verify_advanced_blend_image(actual, mode, srgb, previous=None, *, joint_sample_inputs=False, dither=None,
                                alpha_to_coverage=False):
    clear = advanced_blend_clear(srgb, rgba8=dither is not None)
    size = len(clear)
    samples = 4
    pixels = ((1, 1), (2, 1), (1, 2)) if joint_sample_inputs else ((POINT_X, POINT_Y),)
    untouched = bytearray(actual)
    # Shader mask 0b0101 intersects the coverage mask 0b0011 at alpha 0.5.
    written = (0,) if alpha_to_coverage else (0, 2)
    for (x, y), sample in product(pixels, written):
        offset = ((y * IMAGE_WIDTH + x) * samples + sample) * size
        destination = previous[offset:offset + size] if previous is not None else clear
        shaded = advanced_blend_sample(mode, srgb, destination,
                                       sample_location=(x, y, sample) if joint_sample_inputs else None,
                                       minimum_samples=joint_sample_inputs == 'minimum', dither=dither)
        observed = actual[offset:offset + size]
        location = (x, y, sample) if joint_sample_inputs else sample
        if srgb or dither is not None:
            require(observed == shaded, f'advanced {mode} sample {location} differs: {observed.hex()} != {shaded.hex()}')
        else:
            actual_words = struct.unpack('<4I', observed)
            expected_words = struct.unpack('<4I', shaded)
            # These normalized, finite fixtures allow eight FP32 ULPs for the
            # composed RGB operation order. Alpha stays exact.
            require(actual_words[3] == expected_words[3] and all(
                abs(got - want) <= 8 for got, want in zip(actual_words[:3], expected_words[:3])),
                f'advanced {mode} float sample {location} differs: {actual_words} != {expected_words}')
        untouched[offset:offset + size] = clear
    require(bytes(untouched) == (clear * (IMAGE_WIDTH * IMAGE_HEIGHT * samples)).ljust(4096, b'\xa5'),
            'advanced blend changed an unshaded sample or allocation guard')


def indexed_blend_image(attachment, *, rendered=True, signed=False):
    if attachment == 0:
        clear = (0.125, -0.25, 0.5, 0.375)
        # Reverse subtract using the constant RGB factor; use source alpha.
        rgba = (clear[0] - 0.5 * INDEXED_BLEND_CONSTANT[0], clear[1],
                clear[2] - 1.5 * INDEXED_BLEND_CONSTANT[2], 0.75)
        initial, updated = struct.pack('<4f', *clear), struct.pack('<4f', *rgba)
    elif attachment == 1:
        clear = (0, linear_to_srgb(0.5), 255, round(0.25 * 255))
        # Mix RGB in linear space, preserve R and take maximum alpha.
        rgba = (clear[0], linear_to_srgb((0.125 + srgb_to_linear(clear[1])) * 0.5),
                linear_to_srgb((0.625 + srgb_to_linear(clear[2])) * 0.5),
                round(max(0.5, clear[3] / 255) * 255))
        initial, updated = bytes(clear), bytes(rgba)
    else:
        clear = FRAME_CLEAR[attachment]
        signature = functools.reduce(operator.xor, STAGE_SUMS)
        if signed and attachment == 3:
            signature ^= 0x13579bdf
        # Integer outputs bypass configured arithmetic, and still honor the mask.
        rgba = tuple(signature if INDEXED_BLEND_MASKS[attachment] & (1 << c) else old
                     for c, old in enumerate(clear))
        initial, updated = struct.pack('<4I', *clear), struct.pack('<4I', *rgba)
    samples = 4
    sample_bytes = INDEXED_BLEND_SAMPLE_BYTES[attachment]
    expected = bytearray(initial * (IMAGE_WIDTH * IMAGE_HEIGHT * samples))
    if rendered:
        pixel = (POINT_Y * IMAGE_WIDTH + POINT_X) * samples
        for sample in (0, 2):
            offset = (pixel + sample) * sample_bytes
            expected[offset:offset + sample_bytes] = updated
    return bytes(expected).ljust(4096, b'\xa5')


def verify_blend_continuation(previous, upload, before, ptes, row):
    require(previous.ranges and upload.ranges and previous.ranges[-1][1] <= upload.ranges[0][0] and
            before.ranges == previous.ranges + upload.ranges, 'advanced blend continuation changed physical allocations')
    require(ptes[:8] == b'OGGFPTE1' and len(ptes) > 8 and len(ptes) % 8 == 0,
            'invalid advanced blend continuation PTE packet')
    updates = {}
    for address, pte in struct.iter_unpack('<II', ptes[8:]):
        page = address & ~4095
        require(not address & 3 and pte & 1 and page != row['allocation'] and
                previous.read(address, 4) == bytes(4), 'advanced blend continuation replaced an old mapping or image')
        words = updates.setdefault(page, {})
        require(address not in words, 'advanced blend continuation repeated a PTE update')
        words[address] = pte
    pages = previous.pages.keys() | upload.pages.keys() | before.pages.keys() | updates.keys()
    for page in pages:
        source = previous if page < upload.ranges[0][0] else upload
        expected = bytearray(source.read(page, 4096))
        for address, pte in updates.get(page, {}).items():
            struct.pack_into('<I', expected, address - page, pte)
        require(before.read(page, 4096) == expected, 'advanced blend continuation changed retired RAM or new uploads')


def verify_mesa_images(before, after, rows, row, writable, *, mode='normal'):
    barrier = row.get('framebufferBarrier', False)
    if barrier:
        require(len(rows) == 2 and all(record['images'] == row['images'] for record in rows),
                'framebuffer barrier requires exactly one shared original color attachment')
        rows = (row,)
    verify_guards(before, after, rows, row, writable, mode=mode)
    preserve = mode in (*READ_FAULT_MODES, 'cancel', *PATCH_REPLY_FAILURES) or row.get('rasterDiscard', False)
    last_primitive = row.get('tessellationPrimitives', 1) + row.get('tessellationClipped', 0) - 1
    for record in rows:
        for index, image in enumerate(record['images']):
            start = image['allocation']
            end = start + image['allocationBytes']
            if record is row:
                offset = image['imageOffset']
                require(any(first <= start + offset and start + offset + image['imageBytes'] <= last
                            for first, last in writable), 'command does not own every original MRT image')
                if preserve:
                    expected = before.read(start, end - start)
                elif row.get('indexedBlend', False):
                    expected = indexed_blend_image(index, signed=row['indexedBlend'] == 'signed')
                elif (advanced_blend := row.get('advancedBlend')):
                    previous = before.read(start, end - start) if barrier and row['record'] else None
                    verify_advanced_blend_image(after.read(start, end - start), advanced_blend, row['advancedSrgb'],
                                                previous, joint_sample_inputs=row.get('jointSampleInputs', False),
                                                dither=row.get('jointDither'),
                                                alpha_to_coverage=row.get('jointAlphaToCoverage', False))
                    continue
                else:
                    expected = expected_image(index, vertex_xor=row.get('vertexXor', 0),
                                           short_uniforms=row.get('shortUniforms', False),
                                           patch_recipe=row.get('patchRecipe'),
                                           patch_endpoint=row.get('patchEndpoint'),
                                           instance_divisor=row.get('instanceDivisor', False),
                                           pixel_mask=row.get('pixelMask', False),
                                           ordinary=row.get('ordinaryDraw', False),
                                           attribute_capacity=row.get('attributeCapacity', False),
                                           uniform_rebound=row.get('uniformRebound', False),
                                           upper_geometry_bindings='uniformRebound' in row and row['domain'] == 2,
                                           primitive_id=last_primitive,
                                           tessellation_domain=row['domain'], tessellation_mode=row.get('tessellationMode'),
                                           ordinary_two_patches=row.get('ordinaryTwoPatches', False),
                                           instanced_patches=row.get('instancedPatches', False), index_size=row.get('indexBytes', 1),
                                           full_input_patch=row.get('fullInputPatch', False),
                                           checked_textures=row.get('checkedTextures', False),
                                           buffer_textures=row.get('bufferTextures', False),
                                           gather_textures=row.get('gatherTextures', False),
                                           projective_textures=row.get('projectiveTextures', False),
                                           volume_textures=row.get('volumeTextures', False),
                                           projective_shadow_textures=row.get('projectiveShadowTextures', False),
                                           compressed_textures=row.get('compressedTextures', False),
                                           compressed_format_set=row.get('compressedFormatSet'),
                                           layered_textures=row.get('layeredTextures', False),
                                           multisample_textures=row.get('multisampleTextures', False),
                                           border_textures=row.get('borderTextures', False),
                                           shadow_gather_textures=row.get('shadowGatherTextures', False),
                                           wide_raster_shape=row.get('wideRasterShape'),
                                           polygon_offset='depth' in row,
                                           sampler_arrays=row.get('samplerArrays', False),
                                           texture_extents=row.get('textureExtents', False),
                                           varying_capacity=row.get('varyingCapacity', False),
                                           stage_precision=row.get('stagePrecision', False))
            else:
                require(all(last <= start or first >= end for first, last in writable),
                        'command claims a foreign MRT image')
                expected = before.read(start, end - start)
            actual = after.read(start, end - start)
            if actual != expected:
                differing = next(i for i, (got, want) in enumerate(zip(actual, expected)) if got != want)
                raise ValueError(f'record {row["record"]} MRT{index} byte {differing}: '
                                 f'expected {expected[differing]:02x}, observed {actual[differing]:02x}')
        if depth := record.get('depth'):
            start, size = depth['allocation'], depth['allocationBytes']
            if record is row:
                require(any(first <= start and start + depth['imageBytes'] <= end for first, end in writable),
                        'command does not own the original depth image')
            else:
                require(all(end <= start or first >= start + size for first, end in writable),
                        'command claims a foreign depth image')
            expected = expected_polygon_depth(rendered=record is row and not preserve)
            actual = after.read(start, size)
            if actual != expected:
                differing = next(i for i, (got, want) in enumerate(zip(actual, expected)) if got != want)
                raise ValueError(f'record {row["record"]} D24S8 byte {differing}: '
                                 f'expected {expected[differing]:02x}, observed {actual[differing]:02x}')


def feedback_step(data, phase, opcode):
    require(len(data) >= 32 and data[:8] == b'OGGFT001', 'invalid original feedback command')
    observed, actual_opcode, command, record, count = struct.unpack_from('<IIIQI', data, 8)
    control = opcode == 12
    end = 32 + 16 * count
    require(observed == phase and actual_opcode == opcode and 0 <= command < 256 and 0 < count <= 4096 and
            bool(record) == control and len(data) == end + (512 if control else 0),
            'invalid original feedback command extent or identity')
    trace = tuple(struct.iter_unpack('<4I', data[32:end]))
    require(trace[-1] == (1, 0x11c, 1, 0), 'original feedback command is missing its doorbell')
    registers = {address: value for kind, address, value, _ in trace if kind == 1}
    require(registers.get(0xc8) == opcode and registers.get(0xc4) == command,
            'original feedback command differs from staged registers')
    return registers, record, struct.unpack_from('<128I', data, end) if control else None


def feedback_writable(memory, satp):
    root = (satp & 0x3fffff) << 12
    pages = set()
    for link, in struct.iter_unpack('<I', memory.read(root, 4096)):
        if not link & 1:
            continue
        require(link & 15 == 1, 'protected feedback root has an unexpected leaf')
        for leaf, in struct.iter_unpack('<I', memory.read((link >> 10) << 12, 4096)):
            if leaf & 15 == 7:
                pages.add((leaf >> 10) << 12)
    return [(page, page + 4096) for page in sorted(pages)]


def verify_feedback_capture(before, after, context, row, metadata, begin, draw, code, *,
                            append=False, restored=False):
    require(set(metadata) == {'domain', 'rasterDiscard', 'allocation', 'allocationBytes'},
            'invalid original feedback allocation metadata')
    domain = row['domain']
    discard = domain == 2
    required_flags(metadata, {'domain': domain, 'rasterDiscard': discard, 'allocationBytes': 4096})
    row['rasterDiscard'] = discard
    start = uint(metadata['allocation'], 64)
    require(start and not start & 4095 and start not in {image['allocation'] for image in row['images']},
            'feedback allocation aliases the frame')

    phase = 5 if restored else 0
    begin_regs, control_page, control = feedback_step(begin, phase, 12)
    draw_regs, _, _ = feedback_step(draw, 7 if restored else 1, 15)
    registers = begin_regs | draw_regs
    satp = registers[0x14c]
    require(satp == registers[0x150] == control[41] and
            physical(before, satp, begin_regs[0xf4], 512, 7) == control_page,
            'feedback checkpoint is outside its original private address space')
    require(registers[0xec] == (24 if discard else 16), 'geometry lost its feedback or discard flag')
    protected_graph(before, registers, context, row, code)

    separate = domain == 1
    components = (4, 4, 4, 0) if separate else (12, 0, 0, 0)
    count = 3 if separate else 1
    order = ((64, 0, 8), (8, 64, 0), (0, 8, 64))[domain]
    selectors = tuple(base + component for base in order for component in range(4))
    flags = int(not separate)
    prior = int(restored)
    require(control[:5] == (0x47544601, 512, 1, 4 if restored else 0, context) and
            control[7:14] == (0, flags | (2 if restored else 0), count, *components) and
            control[48:112] == selectors + (0,) * 52,
            'GTF1 lost the original Mesa varying order or stride')
    target_bytes = 128 if append and not separate else 64
    for i in range(count):
        va, end, high = control[16 + i * 3:19 + i * 3]
        require((end | high << 32) == va + target_bytes and
                physical(before, satp, va, target_bytes, 7) == start + 64 + 64 * i,
                'GTF1 target escaped its original byte window')

    require(control[28:36] == tuple(word for stride in components for word in (4 * prior * stride, 0)),
            'GTF1 restore lost the prior target offsets')
    checkpoint = struct.unpack('<128I', after.read(control_page, 512))
    require(checkpoint[:3] == control[:3] and checkpoint[3] == 5 and
            checkpoint[4:8] == control[4:8] and checkpoint[8] == control[8] | 2 and
            checkpoint[9:28] == control[9:28] and
            checkpoint[28:36] == tuple(word for stride in components for word in (4 * (prior + 1) * stride, 0)) and
            checkpoint[36:44] == (prior + 1, 0, prior + 1, 0, 0, satp, 0, 6) and checkpoint[44:] == control[44:],
            'GJP4 eviction lost its acknowledged checkpoint')

    tes = functools.reduce(operator.xor, STAGE_SUMS[:3])
    values = {0: (bits(-0.25), bits(-0.25), 0, bits(1.0)),
              8: (tes ^ STAGE_SUMS[3],) * 4,
              64: tuple(tes ^ constant for constant in (1, 3, 5, 7))}
    words = tuple(word for base in order for word in values[base])
    expected = bytearray(b'\xa5' * 4096)
    for draw_index in range(prior + 1):
        if draw_index == prior:
            require(before.read(start, 4096) == expected, 'feedback target changed before dispatch')
        for i in range(count):
            stride = components[i]
            offset = 64 + i * 64 + draw_index * 4 * stride
            struct.pack_into(f'<{stride}I', expected, offset, *words[i * stride:(i + 1) * stride])
    require(after.read(start, 4096) == expected, 'original GS feedback bytes or target guards changed')
    verify_mesa_images(before, after, (row,), row, feedback_writable(before, satp))
