#!/usr/bin/env python3
"""Opt-in original linked five-stage native compiler/65-view lease CPU proof.

Immutable original Mesa libraries only; no device submission or shader VM.
"""
import argparse
import json
import os
from pathlib import Path
import shlex
import struct
import subprocess
import time
import resource
import re
import runpy
import shutil
from apply_mesa_gles_uniform_patch import OVERLAY_SOURCES, STATE_TRACKER, apply_gles_uniform_patch
from native_sample_compiler_inputs import MESA_LIBRARIES,MESA_UNITS,sha256
from native_joint_geometry_mesa_oracle import (
    ADVANCED_BLEND_EQUATIONS, AMPLIFICATION_LEVELS, BOUNDING_BOX_MODE, DYNAMIC_LEVEL_MODES, FRACTIONAL_COORDINATE_MODES,
    FRACTIONAL_EVEN_COORDINATE_MODES,
    FRACTIONAL_ODD_COORDINATE_MODES, FULL_COORDINATE_SCISSOR_MODES, LEVEL_ONE_MODES, ORDERED_COORDINATE_MODES,
    POINT_COORDINATE_MODES, POINT_MODES, QUAD_FAN_MODES, TESSELLATION_SPACING, TRIANGLE_FAN_MODES, amplified_primitives,
)
from native_sample_graphics_inputs import snapshot
from owner_process_lifetime import stop_group
ROOT=Path(__file__).resolve().parents[1]
from test_native_joint import GPU_UNITS as FOUR_GPU_UNITS
GPU_UNITS=tuple(p for p in FOUR_GPU_UNITS if p not in (
 'userspace/tests/native_joint_resources.c','userspace/tests/native_joint_frontend.cpp',
 'userspace/tests/graphics_uniform_frontend.cpp','userspace/gallium/opengpu_native_joint_frontend.cpp',
 'userspace/gallium/opengpu_native_joint_program.c','userspace/gallium/opengpu_native_joint_constants.c'))+(
 'userspace/gallium/opengpu_native_geometry_emit.c','userspace/gallium/opengpu_native_fragment_v3.c',
 'userspace/gallium/opengpu_native_five_program.c','userspace/gallium/opengpu_native_five_constants.c',
 'userspace/gallium/opengpu_native_five_frontend.c',
 'userspace/tests/native_five_resources.c','userspace/tests/native_five_frontend.cpp')

GEOMETRY_KERNEL = 'scripts/native_joint_geometry_live_kernel.c'
GEOMETRY_UNITS = tuple(unit for unit in GPU_UNITS if unit not in (
    'userspace/tests/native_five_resources.c', 'userspace/tests/native_five_frontend.cpp',
)) + (
    'userspace/gallium/opengpu_native_joint_build_source.c',
    'userspace/gallium/opengpu_native_joint_geometry_build_source.c',
    'userspace/gallium/opengpu_native_five_stage.c',
    'userspace/gallium/opengpu_native_joint_program.c',
    'userspace/gallium/opengpu_native_joint_constants.c',
    'userspace/tests/graphics_uniform_frontend.cpp',
    'userspace/tests/native_joint_geometry_mesa_flow.c', GEOMETRY_KERNEL,
)


def write_full_patch_sources(control, evaluation, *, mixed=False, endpoints=False, outer_level_1=1.0,
                             isoline_coordinates=False, corner_axis=None, inner_level=1.0, two_patches=False,
                             dynamic_level_domain=None, full_input_patch=False, amplification_level=None,
                             bounding_box=False):
    control_header = control.read_text().split('layout(vertices=', 1)[0]
    evaluation_header = evaluation.read_text().split('layout(location=7)', 1)[0]
    signature = '    uint signature = defaults[0].x ^ defaults[255].w;\n'
    signature += ''.join(f'    signature ^= block{index}.data[0].x;\n' for index in range(12))
    a_columns = 2 if mixed else 3
    patch_vectors = 28 if bounding_box else 30
    last_patch_vector = patch_vectors - 1
    patch_out = f'patch out uvec4 patchWords[{patch_vectors}];\n' if mixed else ''
    patch_in = f'patch in uvec4 patchWords[{patch_vectors}];\n' if mixed else ''
    patch_writes = ''
    after_barrier = ''
    if mixed:
        if not bounding_box:
            patch_writes += '        patchWords[0].x = 100u;\n'
        else:
            after_barrier = '''    if (gl_InvocationID == 31)
        patchWords[0].x = floatBitsToUint(gl_BoundingBox[0].x);
'''
        patch_writes += f'        patchWords[{last_patch_vector}].w = 903u;\n'
    if mixed and endpoints:
        patch_writes += '        patchWords[0].w = 227u;\n'
    if bounding_box:
        patch_writes += '''        gl_BoundingBox[0] = vec4(0.75, 0.75, 0.0, 1.0);
        gl_BoundingBox[1] = vec4(1.0);
'''
    patch_mix = f'uvec4(patchWords[0].x, 0u, 0u, patchWords[{last_patch_vector}u * (select ^ 1u)].w);\n'
    if amplification_level is not None:
        outer_levels = (float(amplification_level),) * 4
        inner_levels = (float(amplification_level),) * 2
    elif dynamic_level_domain is None:
        outer_levels = (1.0, outer_level_1, 1.0, 1.0)
        inner_levels = (inner_level, inner_level)
    else:
        # Equal spacing clamps these positive levels to one. The TES still
        # observes their distinct, unclamped bit patterns.
        outer_levels = (0.25, 0.5, 0.75, 0.875)
        inner_levels = (0.375, 0.625)
    input_vertex = 31 if endpoints else 0
    additional_inputs = ''
    control_signature = signature
    if full_input_patch:
        additional_inputs = ''.join(f'layout(location={slot}) in uvec4 from_vertex{slot}[];\n'
                                    for slot in range(1, 15))
        control_signature += ''.join(f'    signature += from_vertex{slot}[31].w;\n'
                                     for slot in range(1, 15))
    component = '.w' if full_input_patch or bounding_box else ''
    constructor = '' if component else 'uvec4'
    payload = 'w' if full_input_patch else 'x'
    control.write_text(control_header + f'''layout(vertices=32) out;
layout(location=15) in uvec4 payload[];
{additional_inputs}out mat{a_columns}x4 a[];
out mat4 b[];
out mat4 c[];
out mat4 d[];
{patch_out}void main() {{
''' + control_signature + f'''    uint id = uint(gl_InvocationID);
    gl_out[gl_InvocationID].gl_Position = gl_in[0].gl_Position;
    a[gl_InvocationID][0]{component} = uintBitsToFloat({constructor}(0x3f800020u + id));
    a[gl_InvocationID][{a_columns - 1}]{component} = uintBitsToFloat({constructor}(0x3f800080u + id));
    b[gl_InvocationID][3]{component} = uintBitsToFloat({constructor}(0x3f810040u + id));
    c[gl_InvocationID][3]{component} = uintBitsToFloat({constructor}(0x3f820040u + id));
    d[gl_InvocationID][3] = uintBitsToFloat(uvec4(0x3f840000u,
        0x3f840001u, 0x3f840002u, 0x3f840003u) + uvec4((signature ^ payload[{input_vertex}].{payload}) & 0xffu) + uvec4(id));
    if (gl_InvocationID == 0) {{
{patch_writes}        gl_TessLevelOuter[0]={outer_levels[0]}; gl_TessLevelOuter[1]={outer_levels[1]};
        gl_TessLevelOuter[2]={outer_levels[2]}; gl_TessLevelOuter[3]={outer_levels[3]};
        gl_TessLevelInner[0]={inner_levels[0]}; gl_TessLevelInner[1]={inner_levels[1]};
    }}
    barrier();
{after_barrier}}}
''')
    if endpoints:
        values = '''    uint commonWord = floatBitsToUint(a[vertex][a_col].w) ^ floatBitsToUint(b[vertex][col].w) ^
        floatBitsToUint(c[vertex][col].w) ^ signature;
    uvec4 shade = uvec4(commonWord) ^ floatBitsToUint(d[vertex][col]);
'''
        if two_patches:
            values = values.replace(' ^ signature;', ' ^ signature ^ uint(gl_PrimitiveID);')
        if mixed:
            values += '    shade ^= ' + patch_mix
        elif dynamic_level_domain is None:
            values += '''    shade.y ^= floatBitsToUint(gl_TessLevelOuter[0]);
    shade.w ^= floatBitsToUint(gl_TessLevelInner[1]);
'''
        if dynamic_level_domain is not None:
            values += '    shade.y ^= floatBitsToUint(gl_TessLevelOuter[defaults[0].z & 3u]);\n'
            if dynamic_level_domain == 1:
                values += '    shade.w ^= floatBitsToUint(gl_TessLevelInner[0]);\n'
            elif dynamic_level_domain == 2:
                values += '    shade.w ^= floatBitsToUint(gl_TessLevelInner[defaults[0].z & 1u]);\n'
    elif mixed:
        # Share the scalar reads across channels to leave room for both
        # per-patch endpoints in the same 512-word TES program.
        values = '''    uint commonWord = floatBitsToUint(a[vertex][a_col].w) ^ floatBitsToUint(b[vertex][col].w) ^
        floatBitsToUint(c[vertex][col].w) ^ floatBitsToUint(a[0][0].w) ^ signature;
    values = uvec4(commonWord) ^ floatBitsToUint(d[vertex][col]) ^
             ''' + patch_mix
    else:
        values = '''    values = floatBitsToUint(a[vertex][a_col]) ^ floatBitsToUint(b[vertex][col]) ^
             floatBitsToUint(c[vertex][col]) ^ floatBitsToUint(d[vertex][col]) ^
             floatBitsToUint(a[0][0]) ^ uvec4(signature);
'''
    vertex = '31u * (select ^ 1u)' if endpoints else '31u ^ select'
    a_column = f'{a_columns - 1}u * (select ^ 1u)' if endpoints else f'{a_columns - 1}u ^ select'
    column = 'defaults[0].y & 3u' if endpoints else '3u ^ select'
    corner_shader = 'layout(location=14) flat out uint coordinate;\n' if corner_axis else ''
    source = evaluation_header + f'''in mat{a_columns}x4 a[];
in mat4 b[];
in mat4 c[];
in mat4 d[];
{patch_in}layout(location=13) flat out uvec4 values;
{corner_shader}void main() {{
''' + signature + f'''    uint select = defaults[0].x & 1u;
    uint vertex = {vertex};
    uint a_col = {a_column};
    uint col = {column};
    gl_Position = gl_in[vertex].gl_Position;
''' + values
    if isoline_coordinates:
        source += '    shade.zw ^= uvec2(floatBitsToUint(gl_TessCoord.x));\n'
    if corner_axis:
        source += f'    coordinate = floatBitsToUint(gl_TessCoord.{corner_axis});\n'
    evaluation.write_text(source + ('    values = shade;\n}\n' if endpoints else '}\n'))
    if endpoints:
        variant = evaluation.with_name(evaluation.stem + '-mutated.tese')
        variant.write_text(source + '    shade.z ^= 0x5a5a5a5au;\n    values = shade;\n}\n')


def write_varying_capacity_sources(geometry, fragment, fragment_texel):
    def interface(direction):
        members = ''.join(f'  flat uvec4 member{i};\n' for i in range(14))
        return f'layout(location=0) {direction} LinkedVaryings {{\n{members}}} varyings;\n'

    gs = geometry.read_text()
    header, main, body = gs.partition('void main()')
    assert main
    exports = ''.join(f'varyings.member{i}=block{i}.data[1023];\n' for i in range(12))
    exports += 'varyings.member12=defaults[0];varyings.member13=defaults[255];\n'
    body = re.sub(r'sum=\(sum\*33u\)\^block\d+\.data\[0\]\.x\^block\d+\.data\[1023\]\.w;\n', '', body)
    body = body.replace('gl_PrimitiveID=gl_PrimitiveIDIn;gl_Layer=0;', '')
    body = body.replace('EmitVertex();', exports + 'EmitVertex();')
    geometry.write_text(header + interface('out') + main + body)

    fs = fragment.read_text()
    header, main, body = fs.partition('void main()')
    sums, assignment, _ = body.partition('color0=forwarded')
    assert main and assignment
    sums = re.sub(r'sum=\(sum\*33u\)\^block(\d+)\.data\[0\]\.x\^block\d+\.data\[1023\]\.w;',
                  r'sum^=block\1.data[1023].w;', sums)
    colors = []
    for attachment, members in enumerate(((0, 3, 7, 13), (1, 5, 8), (2, 6, 9), (4, 10, 11, 12))):
        terms = []
        for index in members:
            rotation = index % 4
            swizzle = 'xyzwxyzw'[rotation:rotation + 4]
            terms.append(f'varyings.member{index}.{swizzle}')
        if attachment == 3:
            terms.extend(('forwarded', 'uvec4(sum,0u,0u,0u)', f'uvec4({fragment_texel},0u,0u,0u)'))
        colors.append(f'color{attachment}=' + '^'.join(terms) + ';\n')
    fragment.write_text(header + interface('in') + main + sums +
                        'gl_SampleMask[0]=gl_SampleMaskIn[0]&5;\n' + ''.join(colors) + '}\n')


def add_stage_precision(shaders):
    # The low nibble of each original default uniform is zero. Keep a
    # runtime operand and use a different exact residual in every stage.
    assignments = ('payload=uvec4(sum)', 'bridge[gl_InvocationID]=payload[gl_InvocationID]^uvec4(sum^uint(gl_PrimitiveID))',
                   'values=bridge[0]^uvec4(sum^uint(gl_PrimitiveID))', 'forwarded=values[0]^uvec4(sum)', 'color2=color0')
    for stage, (shader, assignment) in enumerate(zip(shaders, assignments)):
        step = 2 * stage + 1
        right = (0x3f800000 - 2 * step) | ((stage & 1) << 31)
        bias = '1.0' if stage & 1 else '-1.0'
        code = f'''
    float a=uintBitsToFloat(0x{0x3f800000 + step:x}u + (defaults[0].x & 15u));
    float b=uintBitsToFloat(0x{right:x}u);
    float product=a*b;
    precise float separate=product+({bias});
    precise float fused=fma(a,b,{bias});
    uint proof=floatBitsToUint(fused)^(floatBitsToUint(separate)>>1u);
'''
        channels = ['0u'] * 4
        channels[stage % 4] = 'proof'
        text = shader.read_text()
        assert text.count(assignment + ';') == 1
        shader.write_text(text.replace(assignment + ';', code + assignment + '^uvec4(' + ','.join(channels) + ');'))


def write_geometry_sources(directory, *, vertex_mutation=False, full_patch=False, mixed_patch=False,
                           pixel_mask=False, feedback=False, attribute_capacity=False, uniform_rebind=False,
                           patch_endpoints=False, tessellation_mode=None, full_input_patch=False,
                           checked_textures=False, buffer_textures=False, gather_textures=False, layered_textures=False,
                           multisample_textures=False, border_textures=False, sampler_arrays=False,
                           shadow_gather_textures=False, compressed_textures=False, compressed_format_matrix=False,
                           indexed_blend=False, advanced_blend=None, texture_extents=False, volume_extent=False,
                           projective_textures=False, volume_textures=False,
                           projective_shadow_textures=False, varying_capacity=False, joint_sample_inputs=None, stage_precision=False):
    sampler_arrays = sampler_arrays or varying_capacity
    two_patches = os.getenv('OPENGPU_TEST_ORDINARY_TWO_PATCHES') == '1'
    wide_line = os.getenv('OPENGPU_TEST_WIDE_RASTER_SHAPE') == 'line'
    polygon_offset = os.getenv('OPENGPU_TEST_POLYGON_OFFSET') == '1'
    assert not (wide_line or polygon_offset) or (gather_textures and pixel_mask and not two_patches)
    dynamic_levels = tessellation_mode in DYNAMIC_LEVEL_MODES
    amplification_level = AMPLIFICATION_LEVELS.get(tessellation_mode)
    bounding_box = tessellation_mode == BOUNDING_BOX_MODE
    fractional_even = tessellation_mode in FRACTIONAL_EVEN_COORDINATE_MODES
    fractional_odd = tessellation_mode in FRACTIONAL_ODD_COORDINATE_MODES
    outer_level_1 = 1.0
    if tessellation_mode and tessellation_mode not in LEVEL_ONE_MODES and not dynamic_levels and not bounding_box:
        outer_level_1 = 2.25 if fractional_even or tessellation_mode == 'fractional-even' else 1.25
    winding, axis = ORDERED_COORDINATE_MODES.get(tessellation_mode, (None, None))
    clockwise = tessellation_mode == 'fractional-odd' or winding == 'cw'
    for index, domain in enumerate(('isolines', 'triangles', 'quads')):
        isoline_coordinates = (index == 0 and tessellation_mode is not None and
                               not dynamic_levels and amplification_level is None and not bounding_box)
        quad_fan = index == 2 and tessellation_mode in QUAD_FAN_MODES
        ordered = (index != 0 and tessellation_mode in LEVEL_ONE_MODES or
                   index == 1 and tessellation_mode in TRIANGLE_FAN_MODES or quad_fan or
                   index != 0 and (tessellation_mode in FRACTIONAL_COORDINATE_MODES or
                                   tessellation_mode in POINT_COORDINATE_MODES))
        corner_axis = axis if ordered else None
        name = f'domain-{index}'
        write_sources(directory, name, False, full_input_patch=full_input_patch)
        if attribute_capacity:
            vertex = directory / f'{name}.vert'
            declarations = []
            signature = []
            for slot in range(1, 16):
                attr = f'input{slot}'
                declarations.append(f'layout(location={slot}) in uvec4 {attr};\n')
                component = 'xyzw'[(slot - 1) % 4]
                signature.append(f'sum=(sum*33u)^{attr}.{component};\n')
            text = vertex.read_text().replace('void main()', ''.join(declarations) + 'void main()', 1)
            vertex.write_text(text.replace('gl_Position=position;', ''.join(signature) + 'gl_Position=position;', 1))
        if os.getenv('OPENGPU_TEST_INSTANCED_PATCHES') == '1':
            vertex = directory / f'{name}.vert'
            text = vertex.read_text().replace(
                'void main()', 'layout(location=1) in vec4 instanceOffset;\nvoid main()', 1)
            text = text.replace('gl_Position=position;', 'gl_Position=position+instanceOffset;', 1)
            vertex.write_text(text.replace('payload=uvec4(sum);',
                                           'sum ^= uint(gl_VertexID) ^ (uint(gl_InstanceID) << 6u);\n'
                                           'payload=uvec4(sum);', 1))
        if vertex_mutation:
            anchor = 'payload=uvec4(sum);'
            vertex = (directory / f'{name}.vert').read_text()
            assert vertex.count(anchor) == 1
            (directory / f'{name}-mutated.vert').write_text(vertex.replace(anchor, 'payload=uvec4(sum^0x5aa55aa5u);'))
        if patch_endpoints:
            vertex = directory / f'{name}.vert'
            vertex.write_text(vertex.read_text().replace(
                'payload=uvec4(sum);', 'payload=uvec4(sum^floatBitsToUint(position.x));'))
        fragment = directory / f'{name}.frag'
        output = ('gl_SampleMask[0]=gl_SampleMaskIn[0]&5;' if pixel_mask else
                  'color0^=uvec4(floatBitsToUint(gl_PointCoord.x)^floatBitsToUint(gl_PointCoord.y));')
        fragment.write_text(fragment.read_text().replace('color1=color0;', output + 'color1=color0;'))
        if indexed_blend:
            fragment.write_text(fragment.read_text()
                .replace('out uvec4 color0;', 'out vec4 color0;')
                .replace('out uvec4 color1;', 'out vec4 color1;')
                .replace('color0=forwarded', 'uvec4 signature=forwarded')
                .replace('color1=color0;color2=color0;color3=color0;',
                         'color0=vec4(0.5,-0.125,1.5,0.75);color1=vec4(0.25,0.125,0.625,0.5);'
                         'color2=signature;color3=signature;'))
            if indexed_blend == 'signed':
                fragment.write_text(fragment.read_text()
                    .replace('out uvec4 color3;', 'out ivec4 color3;')
                    .replace('color3=signature;', 'color3=ivec4(signature^uvec4(0x13579bdfu));'))
        elif advanced_blend:
            text = re.sub(r'layout\(location=[1-3]\) out uvec4 color[1-3];', '', fragment.read_text())
            sample_colors = '0.375,0.0625'
            if joint_sample_inputs:
                text = text.replace('void main()', 'layout(location=0) smooth in float signal;\nvoid main()')
                sample_colors = 'signal, signal * 0.5' if joint_sample_inputs == 'minimum' else (
                    'interpolateAtSample(signal, gl_SampleID ^ 1) + signal * 0.125 + gl_SamplePosition.y * 0.0625,'
                    'interpolateAtOffset(signal, vec2(gl_SamplePosition.y - 0.5, 0.0)) * 0.5 + float(gl_SampleID) * 0.125')
            fragment.write_text(text
                .replace('layout(location=0) out uvec4 color0;',
                         f'layout(blend_support_{advanced_blend}) out;layout(location=0) out vec4 color0;')
                .replace('color0=forwarded', 'uvec4 signature=forwarded')
                .replace('color1=color0;color2=color0;color3=color0;',
                         f'color0=vec4(uintBitsToFloat(0x3e400000u|(signature.x&7u)),{sample_colors},0.5);'))
        geometry = directory / f'{name}.geom'
        text = geometry.read_text()
        if not wide_line:
            layout = ('layout(triangle_strip,max_vertices=3)' if joint_sample_inputs or (polygon_offset and index == 1) else
                      'layout(points,max_vertices=2)')
            text = text.replace('layout(line_strip,max_vertices=2)', layout)
        if uniform_rebind and domain == 'quads':
            text, changed = re.subn(r'(?<=binding=)(3[6-9]|4[0-7])\b',
                                    lambda match: str(int(match[0]) + 12), text)
            assert changed == 12
        if feedback:
            fragment.write_text(fragment.read_text().replace('layout(location=15) flat in uvec4 forwarded',
                                                             'layout(location=1) flat in uvec4 forwarded'))
            text = text.replace('layout(location=15) flat out uvec4 forwarded;',
                                'layout(location=1) flat out uvec4 forwarded;\n'
                                'layout(location=15) flat out uvec4 capture_only;')
            text = text.replace('gl_PrimitiveID=gl_PrimitiveIDIn;',
                                'capture_only=values[0]^uvec4(1u,3u,5u,7u);gl_PrimitiveID=gl_PrimitiveIDIn;')
        if index:
            text = text.replace('layout(lines) in;', 'layout(triangles) in;')
            if tessellation_mode is None and not two_patches:
                text = text.replace('EmitVertex();EndPrimitive();',
                                    'if(gl_PrimitiveIDIn==0){EmitVertex();EndPrimitive();}')
            control = directory / f'{name}.tesc'
            control.write_text(control.read_text().replace(
                'gl_TessLevelOuter[gl_InvocationID]=1.;',
                'if(gl_InvocationID==0){gl_TessLevelOuter[0]=1.;gl_TessLevelOuter[1]=1.;'
                'gl_TessLevelOuter[2]=1.;gl_TessLevelOuter[3]=1.;gl_TessLevelInner[0]=1.;gl_TessLevelInner[1]=1.;}'))
            evaluation = directory / f'{name}.tese'
            evaluation.write_text(evaluation.read_text().replace(
                'layout(isolines,equal_spacing)', f'layout({domain},equal_spacing,ccw)').replace(
                'gl_in[0].gl_Position+vec4(gl_TessCoord.x,0.,0.,0.)', 'gl_in[0].gl_Position'))
        if tessellation_mode is not None:
            point = tessellation_mode in POINT_MODES
            spacing = ('equal' if point or tessellation_mode in ORDERED_COORDINATE_MODES or
                       dynamic_levels or amplification_level is not None or bounding_box
                       else tessellation_mode.replace('-', '_'))
            if fractional_even:
                spacing = 'fractional_even'
            elif fractional_odd:
                spacing = 'fractional_odd'
            winding_qualifier = ',cw' if clockwise else ',ccw'
            modifiers = (winding_qualifier if index else '') + (',point_mode' if point else '')
            evaluation = directory / f'{name}.tese'
            old_layout = f'layout({domain},equal_spacing{",ccw" if index else ""}) in;'
            evaluation.write_text(evaluation.read_text().replace(
                old_layout, f'layout({domain},{spacing}_spacing{modifiers}) in;'))
            if point:
                text = text.replace('layout(triangles) in;' if index else 'layout(lines) in;', 'layout(points) in;')
            if amplification_level is not None:
                # Publish all GS outputs for the retirement counters. Only the
                # last primitive enters the bin arena and shades the target.
                last = amplified_primitives(index, amplification_level) - 1
                text = text.replace('gl_Position=gl_in[0].gl_Position;', f'''vec4 position=gl_in[0].gl_Position;
position.z = gl_PrimitiveIDIn == {last} ? position.z : -2.0;
gl_Position=position;
''')
            if isoline_coordinates or corner_axis:
                # Primitive IDs 0–3 use the inner 2×2 pixels; IDs 4–5 use the top row.
                x_bits = '((primitive & 1u) << 31u)'
                y_bits = '((primitive & 2u) << 30u)'
                if fractional_even or fractional_odd:
                    x_bits += ' ^ ((primitive & 8u) << 19u) ^ ((primitive & 8u) << 20u) ^ ((primitive & 8u) << 21u)'
                if tessellation_mode in FULL_COORDINATE_SCISSOR_MODES:
                    y_bits += ' ^ ((primitive & 4u) << 20u) ^ ((primitive & 4u) << 21u) ^ ((primitive & 4u) << 22u)'
                text = text.replace('gl_Position=gl_in[0].gl_Position;', f'''vec4 position = gl_in[0].gl_Position;
uint primitive = uint(gl_PrimitiveIDIn);
position.x = uintBitsToFloat(floatBitsToUint(position.x) ^ {x_bits});
position.y = uintBitsToFloat(floatBitsToUint(position.y) ^ {y_bits});
gl_Position = position;
''')
            if isoline_coordinates or corner_axis:
                if isoline_coordinates and not point:
                    text = text.replace('forwarded=values[0]^uvec4(sum);',
                                        'forwarded=values[0]^uvec4(sum);forwarded.w=values[1].w^sum;')
                if corner_axis:
                    text = text.replace('layout(location=13) flat in uvec4 values[];',
                                        'layout(location=13) flat in uvec4 values[];\n'
                                        'layout(location=14) flat in uint coordinate[];')
                    export = ('forwarded.x ^= coordinate[0];' if point else
                              'forwarded.xyz ^= uvec3(coordinate[0], coordinate[1], coordinate[2]);')
                    text = text.replace('forwarded=values[0]^uvec4(sum);', f'forwarded=values[0]^uvec4(sum);\n{export}\n')
        geometry.write_text(text)
        if full_patch or mixed_patch:
            write_full_patch_sources(directory / f'{name}.tesc', directory / f'{name}.tese', mixed=mixed_patch,
                                     endpoints=patch_endpoints, outer_level_1=outer_level_1,
                                     isoline_coordinates=isoline_coordinates, corner_axis=corner_axis,
                                     inner_level=3.0 if fractional_odd else 1.0, two_patches=two_patches,
                                     dynamic_level_domain=index if dynamic_levels else None,
                                     full_input_patch=full_input_patch, amplification_level=amplification_level,
                                     bounding_box=bounding_box)
        volume = volume_extent and index == 1
        if (checked_textures or buffer_textures or gather_textures or layered_textures or multisample_textures or
                border_textures or sampler_arrays or shadow_gather_textures or compressed_textures or projective_textures or
                volume_textures or projective_shadow_textures or texture_extents or volume):
            vertex = directory / f'{name}.vert'
            control = directory / f'{name}.tesc'
            evaluation = directory / f'{name}.tese'
            stencil = (layered_textures or texture_extents) and index == 1
            cube_array = layered_textures and not stencil
            astc_extent = texture_extents and not stencil
            integer_border = border_textures and index == 1
            target = 'samplerBuffer' if buffer_textures else 'sampler2D'
            if volume_textures:
                target = 'sampler3D'
            if stencil or cube_array:
                target = 'usampler2DArray' if stencil else 'samplerCubeArray'
            if texture_extents and index == 2:
                target = 'samplerCube'
            if volume:
                target = 'sampler3D'
            if multisample_textures:
                target = 'sampler2DMSArray' if index else 'sampler2DMS'
            if integer_border:
                target = 'usampler2D'
            if shadow_gather_textures:
                target = ('sampler2DShadow', 'sampler2DArrayShadow', 'samplerCubeArrayShadow')[index]
            if projective_shadow_textures:
                target = 'sampler2DShadow'
            declaration = f'layout(binding=95) uniform highp {target} stage_image;\n'
            if compressed_format_matrix:
                declaration += ('uint textureSignature(vec4 value) {\n'
                                '  uvec4 u = floatBitsToUint(value);\n'
                                '  return u.x ^ ((u.y << 7u) | (u.y >> 25u)) ^\n'
                                '         ((u.z << 13u) | (u.z >> 19u)) ^ ((u.w << 21u) | (u.w >> 11u));\n'
                                '}\n')
            if sampler_arrays:
                declaration = 'layout(binding=80) uniform highp sampler2D stage_image[16];\n'
            fetch = ('texelFetch(stage_image,1)' if buffer_textures
                     else 'texelFetch(stage_image,ivec2(0),0)')
            sample = fetch if buffer_textures else 'textureLod(stage_image,vec2(0.5),0.0)'
            size = 'textureSize(stage_image)' if buffer_textures else 'textureSize(stage_image,0).x'
            # The three domains carry plain, runtime-offset and independent-offset gather.
            gather_forms = (
                ('textureGather', ''),
                ('textureGatherOffset', ',ivec2(int(defaults[0].y & 3u),-1)'),
                ('textureGatherOffsets', ',ivec2[4](ivec2(-8,7),ivec2(2,-3),ivec2(3,2),ivec2(7,-8))'),
            )
            gather, offsets = gather_forms[index]
            fragment_sample = sample
            if checked_textures:
                fragment_sample = 'textureGrad(stage_image,vec2(0.5),vec2(0.25,0.0),vec2(0.0,0.25))'
            evaluation_fetch = control_sample = None
            if volume:
                fetch = 'texelFetch(stage_image,ivec3(255),0)'
                control_sample = 'textureLod(stage_image,vec3(0.998046875),0.0)'
                sample = fragment_sample = 'textureLod(stage_image,vec3(0.5),8.0)'
                size = 'textureSize(stage_image,0).z'
            elif texture_extents:
                if stencil:
                    fetch = sample = fragment_sample = 'texelFetch(stage_image,ivec3(1,1,255),0)'
                    size = 'textureSize(stage_image,0).z'
                else:
                    edge, center = (
                        ('vec2(0.999755859375)', 'vec2(0.5)') if index == 0 else
                        ('vec3(-0.99951171875,-0.99951171875,-1.)', 'vec3(0.,0.,-1.)')
                    )
                    fetch = control_sample = f'textureLod(stage_image,{edge},0.0)'
                    sample = f'textureLod(stage_image,{center},11.0)'
                    fragment_sample = sample
            elif volume_textures:
                projector = 'uintBitsToFloat(0x40000000u | (defaults[0].x & 1u))'
                if volume_textures in ('offset', 'gradient'):
                    # The projected mip-one texel is (2,0,1). Move to
                    # (1,1,3) before mirrored repeat selects slice zero.
                    fetch = sample = fragment_sample = (
                        f'textureProjLodOffset(stage_image,vec4(1.25,0.25,1.5,{projector}),1.0,ivec3(-1,1,2))')
                    if volume_textures == 'gradient':
                        # Only dR/dy selects mip one. Keep TES on explicit LOD.
                        evaluation_fetch = fetch
                        fetch = fragment_sample = (
                            f'textureProjGradOffset(stage_image,vec4(1.25,0.25,1.5,{projector}),'
                            'vec3(0.0),vec3(0.0,0.0,0.5),ivec3(-1,1,2))')
                else:
                    fetch = sample = fragment_sample = f'textureProjLod(stage_image,vec4(0.75,0.75,3.5,{projector}),1.0)'
                size = 'textureSize(stage_image,1).z'
            elif projective_textures:
                # After division these are the centers of the TCS control
                # texels in the three ordinary 4x4 texture fixtures.
                x, y = (('0.75', '1.25'), ('0.25', '0.75'), ('0.75', '0.25'))[index]
                projector = 'uintBitsToFloat(0x40000000u | (defaults[0].x & 1u))'
                fetch = sample = fragment_sample = f'textureProj(stage_image,vec3({x},{y},{projector}))'
            elif projective_shadow_textures:
                # The divisor moves the three lookups to distinct texel centers and
                # brings the reference below the larger of the two uploaded depths.
                x, y = (('0.75', '0.75'), ('1.25', '1.25'), ('1.75', '0.75'))[index]
                projector = 'uintBitsToFloat(0x40000000u | (defaults[0].x & 1u))'
                fetch = sample = fragment_sample = f'textureProj(stage_image,vec4({x},{y},1.0,{projector}))'
            elif compressed_textures:
                lod = (1, 0, 1)[index]
                sample = fragment_sample = f'textureLod(stage_image,vec2(0.97,0.96),{lod}.0)'
                x, y = (17 >> lod) - 1, (13 >> lod) - 1
                evaluation_fetch = f'texelFetch(stage_image,ivec2({x},{y}),{lod})'
                fetch = sample
                size = f'textureSize(stage_image,{lod}).x'
            elif shadow_gather_textures:
                directions = ('vec2(0.5)', 'vec3(0.5,0.5,1.)', 'vec4(0.,0.,1.,1.)')
                reference = 'uintBitsToFloat(0x3f000000u | (defaults[0].x & 1u))'
                # Cube gathers have no offset forms.
                call, shadow_offsets = (gather_forms[1], gather_forms[2], gather_forms[0])[index]
                fetch = sample = fragment_sample = f'{call}(stage_image,{directions[index]},{reference}{shadow_offsets})'
                lookup_coordinates = (f'vec3(0.5,0.5,{reference})', f'vec4(0.5,0.5,1.,{reference})',
                                      f'{directions[2]},{reference}')[index]
                shadow_lookup = f'texture(stage_image,{lookup_coordinates})'
                shadow_vertex_lookup = (f'textureLod(stage_image,{lookup_coordinates},0.0)'
                                        if index == 0 else shadow_lookup)
                size = 'textureSize(stage_image,0).' + ('z' if index else 'x')
            elif stencil:
                fetch = sample = fragment_sample = 'texelFetch(stage_image,ivec3(1,0,1),0)'
                size = 'textureSize(stage_image,0).z'
            elif cube_array:
                direction = 'vec4(0.,0.,1.,0.)' if index == 0 else 'vec4(-1.,0.,0.,1.)'
                fetch = f'textureGather(stage_image,{direction},{{component}})'
                sample = f'textureLod(stage_image,{direction},0.0)'
                fragment_sample = f'texture(stage_image,{direction})'
                size = 'textureSize(stage_image,0).z'
            elif multisample_textures:
                coordinates = 'ivec3(2,1,1)' if index else 'ivec2(2,1)'
                mask = 3 if index == 2 else 1
                fetch, control_sample, evaluation_fetch, sample, fragment_sample = (
                    f'texelFetch(stage_image,{coordinates},int(defaults[0].{component} & {mask}u))'
                    for component in ('x', 'y', 'z', 'w', 'y')
                )
                size = 'textureSize(stage_image).' + ('z' if index else 'x')
            elif border_textures:
                coordinates = 'vec2(0.,0.5)' if index == 2 else 'vec2(-0.75,0.5)'
                sample = f'textureLod(stage_image,{coordinates},0.0)'
                fragment_sample = f'texture(stage_image,{coordinates})'
                fetch = 'textureGather(stage_image,vec2(0.,0.5),{component})' if integer_border else sample

            def texel(value, channel, tap):
                if projective_shadow_textures:
                    return value
                if shadow_gather_textures:
                    return f'{value}.{tap}'
                if (cube_array or integer_border) and value == fetch:
                    return value.format(component="rgba".index(channel)) + '.' + tap
                if gather_textures:
                    return f'{gather}(stage_image,vec2(0.5){offsets},{"rgba".index(channel)}).{tap}'
                return f'{value}.{channel}'

            def texel_bits(value, channel, tap, fragment_stage=False):
                if compressed_format_matrix:
                    return f'textureSignature({value})'
                expression = texel(value, channel, tap)
                if shadow_gather_textures:
                    lookup = shadow_lookup if fragment_stage else shadow_vertex_lookup
                    return f'floatBitsToUint({expression}) ^ floatBitsToUint({lookup})'
                return expression if stencil or integer_border else f'floatBitsToUint({expression})'

            vertex_text = vertex.read_text().replace('void main()', declaration + 'void main()', 1)
            vertex_channel = "g" if astc_extent or volume else "r"
            vertex.write_text(vertex_text.replace('payload=uvec4(sum);',
                f'payload=uvec4(sum);payload.w ^= {texel_bits(fetch, vertex_channel, "w")};'))
            control_text = control.read_text().replace('void main()', declaration + 'void main()', 1)
            assignment = 'gl_TessLevelOuter[gl_InvocationID]=1.;' if not index else 'gl_TessLevelOuter[0]=1.;'
            assert control_text.count(assignment) == 1
            level = texel(control_sample or sample, "r", "x")
            if stencil or integer_border:
                level = f'float({level})'
            if shadow_gather_textures:
                level = f'({level} * {shadow_vertex_lookup})'
            control.write_text(control_text.replace(assignment, assignment.replace('1.;', f'{level};')))
            evaluation_text = evaluation.read_text().replace('void main()', declaration + 'void main()', 1)
            evaluation.write_text(evaluation_text[:-2] +
                f'values.x ^= {texel_bits(evaluation_fetch or fetch, "r" if stencil else "g", "y")};}}\n')
            geometry_text = geometry.read_text().replace('void main()', declaration + 'void main()', 1)
            geometry.write_text(geometry_text.replace('gl_PrimitiveID=gl_PrimitiveIDIn;',
                f'forwarded.y ^= {texel_bits(sample, "r" if stencil or compressed_textures else "b", "z")};'
                f'forwarded.z ^= uint({size});gl_PrimitiveID=gl_PrimitiveIDIn;'))
            fragment_text = fragment.read_text().replace('void main()', declaration + 'void main()', 1)
            fragment_texel = texel_bits(fragment_sample, "r" if stencil else "g", "w", fragment_stage=True)
            fragment.write_text(fragment_text.replace('color3=color0;',
                f'color3=color0^uvec4({fragment_texel},0u,0u,0u);'))
            if stage_precision:
                add_stage_precision((vertex, control, evaluation, geometry, fragment))
            if varying_capacity and index == 1:
                write_varying_capacity_sources(geometry, fragment, fragment_texel)
            if sampler_arrays:
                for shader, component in zip((vertex, control, evaluation, geometry, fragment), 'xyzwy'):
                    index_expression = f'int(15u * ((defaults[0].{component} ^ {index & 1}u) & 1u))'
                    shader.write_text(shader.read_text().replace('stage_image,', f'stage_image[{index_expression}],'))
        if wide_line:
            text = geometry.read_text()
            emit = 'EmitVertex();EndPrimitive();'
            assert text.count(emit) == 1
            geometry.write_text(text.replace(emit, '''uvec4 line_payload=forwarded;
gl_Position=vec4(-0.75,-0.25,0.0,1.0);EmitVertex();
gl_Position=vec4(0.75,-0.25,0.0,1.0);forwarded=line_payload;
gl_PrimitiveID=gl_PrimitiveIDIn;gl_Layer=0;EmitVertex();EndPrimitive();'''))
        if polygon_offset and index == 1:
            text = geometry.read_text()
            emit = 'EmitVertex();EndPrimitive();'
            assert text.count(emit) == 1
            geometry.write_text(text.replace(emit, '''uvec4 triangle_payload=forwarded;
gl_Position=vec4(-0.53125,-0.53125,-0.5,1.0);EmitVertex();
gl_Position=vec4(0.46875,-0.53125,0.0,1.0);forwarded=triangle_payload;
gl_PrimitiveID=gl_PrimitiveIDIn;gl_Layer=0;EmitVertex();
gl_Position=vec4(-0.53125,0.46875,-0.5,1.0);forwarded=triangle_payload;
gl_PrimitiveID=gl_PrimitiveIDIn;gl_Layer=0;EmitVertex();EndPrimitive();'''))
        if joint_sample_inputs:
            text = geometry.read_text().replace('void main()', 'layout(location=0) smooth out float signal;\nvoid main()')
            emit = 'EmitVertex();EndPrimitive();'
            assert text.count(emit) == 1
            top_signal = '0.25' if joint_sample_inputs == 'minimum' else '0.125'
            geometry.write_text(text.replace(emit, f'''uvec4 triangle_payload=forwarded;
gl_Position=vec4(-0.5,-0.4375,0.0,1.0);signal=0.125;EmitVertex();
gl_Position=vec4(0.5,-0.4375,0.0,1.0);signal=0.375;forwarded=triangle_payload;
gl_PrimitiveID=gl_PrimitiveIDIn;gl_Layer=0;EmitVertex();
gl_Position=vec4(-0.5,0.5625,0.0,1.0);signal={top_signal};forwarded=triangle_payload;
gl_PrimitiveID=gl_PrimitiveIDIn;gl_Layer=0;EmitVertex();EndPrimitive();'''))

def check_geometry_handoff(prefix):
    """Strict test artifact reader; exported compiler data grants no permission."""
    def require(condition,message):
        if not condition:raise ValueError(message)
    def pairs(items):
        result={}
        for key,value in items:
            require(key not in result,'duplicate handoff key');result[key]=value
        return result
    def uint(value):return type(value) is int and 0<=value<=0xffffffff
    prefix=Path(prefix);name=prefix.name;parent=prefix.parent.resolve(strict=True)
    require(re.fullmatch(r'[a-z0-9-]+',name) is not None,'unsafe recipe stem')
    files={}
    def read(path):
        require(path.is_file() and not path.is_symlink() and path.parent.resolve()==parent,'unsafe handoff path')
        data=path.read_bytes();files[str(path.resolve())]=sha256(path);return data
    data=read(prefix.with_suffix('.geometry.json'))
    j=json.loads(data,object_pairs_hook=pairs,parse_constant=lambda _:(_ for _ in ()).throw(ValueError('nonfinite JSON')))
    require(set(j)=={'schema','codeWords','tesOutputComponents','geometry','inputSources','outputSources',
                    'evaluationComponents','constantBytes','activeMask','uniforms'},'handoff key set')
    require(j['schema']=='opengpu-test-only-mesa-geometry-v1','handoff schema')
    def array(key,n):
        v=j[key];require(type(v) is list and len(v)==n and all(map(uint,v)),key);return v
    g=array('geometry',11);ins=array('inputSources',64);sizes=array('constantBytes',13)
    require(g[0]==1 and g[1]==1 and g[2]==2 and 1<=g[3]<=32 and g[4]<=2 and 1<=g[5]<=256,'GS header')
    require(g[6]<=64 and g[7]<=64 and g[8]<=3 and g[5]*(g[7]+bin(g[8]).count('1'))<=1024 and g[9]<=16 and g[10]<=16,'GS capacity')
    require(uint(j['tesOutputComponents']) and 1<=j['tesOutputComponents']<=64 and j['activeMask']==4095,'TES/UBO dimensions')
    for key,n in (('outputSources',68),('evaluationComponents',64)):
        require(type(j[key]) is list and len(j[key])==n,key)
        require(all(type(v) is list and len(v)==2 and all(map(uint,v)) and v[0]<=1 for v in j[key]),key)
    for i,(valid,component) in enumerate(j['evaluationComponents']):
        require((valid==1 and component<j['tesOutputComponents'] and ins[i]<68) if i<g[6]
                else (valid==0 and component==0 and ins[i]==0),'noncanonical evaluation map')
    for i,(valid,source) in enumerate(j['outputSources']):
        require((i<4+4*g[10] and source<g[7]) if valid else source==0,'noncanonical output map')
    code=read(prefix.with_suffix('.gs.words'))
    require(uint(j['codeWords']) and 1<=j['codeWords']<=512 and len(code)==4*j['codeWords'],'original code length/EOF')
    require(type(j['uniforms']) is list and len(j['uniforms'])==13,'GS13 view count')
    for i,v in enumerate(j['uniforms']):
        require(type(v) is dict and set(v)=={'handle','offset','bytes','file'},'view keys')
        require(uint(v['handle']) and v['handle'] and type(v['offset']) is str and re.fullmatch(r'0|[1-9][0-9]*',v['offset']) and int(v['offset'])<=0xffffffffffffffff,'original view identity')
        require(uint(v['bytes']) and v['bytes']==(4096 if i==0 else 16384) and sizes[i]<=v['bytes'],'original view bounds')
        require(v['file']==f'{name}.gs-uniform-{i}.bin','view path escape')
        require(len(read(parent/v['file']))==v['bytes'],'view EOF/extent')
    require(len({v['handle'] for v in j['uniforms'][1:]})==1,'same-GEM identity lost')
    require(len({v['offset'] for v in j['uniforms'][1:]})==12,'same-GEM distinct views lost')
    return j,files

def check_five_chain_handoff(prefix):
    from five_stage_source_preflight import verify_case
    prefix=Path(prefix)
    case=verify_case(prefix.parent,prefix.name)
    return case.metadata,{str((prefix.parent/name).resolve()):digest for name,digest in case.files.items()}

def main():
    ap=argparse.ArgumentParser(description=__doc__);ap.add_argument('--build',type=Path,required=True)
    ap.add_argument('--geometry-handoff',action='store_true',help='export original GS layout/maps and 13 retained byte views for explicit offline ISA qualification; no provider permission')
    ap.add_argument('--five-chain-only',action='store_true',help='run only original full5 and pointcoord; skip ABI7/ABI10/pixel-mask/centroid/depth')
    producer = ap.add_mutually_exclusive_group()
    producer.add_argument('--joint-geometry-producer', action='store_true',
                          help='build original five-stage sources for the private geometry DUT replay')
    producer.add_argument('--public-gl-vertex-producer', action='store_true',
                          help='build the public Mesa GL graphics resource fixtures')
    ap.add_argument('--rendered-attachment-compute', action='store_true',
                    help='include the original compute host in the rendered attachment producer')
    ap.add_argument('--gpu-indirect-draw-compute', action='store_true',
                    help='include the original ESSL compiler and compute host in the GL indirect draw producer')
    geometry_cases=ap.add_mutually_exclusive_group()
    geometry_cases.add_argument('--geometry-vertex-mutation',action='store_true',
                    help='also generate the three original geometry vertex shader variants')
    geometry_cases.add_argument('--geometry-full-patch',action='store_true',
                    help='generate original 32-by-64 TES programs for private geometry CPU preflight')
    geometry_cases.add_argument('--geometry-mixed-patch', action='store_true',
                    help='generate original 32-by-60 plus 120 per-patch component programs')
    geometry_cases.add_argument('--geometry-uniform-rebind', action='store_true',
                    help='cover API bindings 48 through 59 in the quad GS')
    geometry_cases.add_argument('--geometry-stage-precision', action='store_true',
                    help='check precise consumers and explicit FMA across the five buffer-texture stages')
    ap.add_argument('--geometry-pixel-mask', action='store_true',
                    help='generate GS-linked ESSL sample mask outputs for ABI10')
    ap.add_argument('--geometry-attribute-capacity', action='store_true',
                    help='generate an original VS using all 16 vertex attribute slots')
    ap.add_argument('--geometry-feedback', action='store_true',
                    help='add a linked GS varying that only transform feedback consumes')
    geometry_textures = ap.add_mutually_exclusive_group()
    geometry_textures.add_argument('--geometry-varying-capacity', action='store_true',
                                   help='generate a 60-component linked GS/FS interface with 16 samplers per stage')
    geometry_textures.add_argument('--geometry-checked-textures', action='store_true',
                                   help='generate linked five-stage 2D texture operations at API unit 95')
    geometry_textures.add_argument('--geometry-buffer-textures', action='store_true',
                                   help='generate linked five-stage buffer texture operations at API unit 95')
    geometry_textures.add_argument('--geometry-gather-textures', action='store_true',
                                   help='generate linked five-stage gather forms at API unit 95')
    geometry_textures.add_argument('--geometry-layered-textures', action='store_true',
                                   help='generate linked cube-array and stencil array operations at API unit 95')
    geometry_textures.add_argument('--geometry-texture-extents', action='store_true',
                                   help='generate linked fetches at the 2048-pixel and 256-layer texture limits')
    geometry_textures.add_argument('--geometry-volume-extent', action='store_true',
                                   help='generate linked fetches and sampling at the 256-texel volume limit')
    geometry_textures.add_argument('--geometry-multisample-textures', action='store_true',
                                   help='generate linked 2D multisample and array operations at API unit 95')
    geometry_textures.add_argument('--geometry-border-textures', action='store_true',
                                   help='generate linked float and integer border sampling at API unit 95')
    geometry_textures.add_argument('--geometry-sampler-arrays', action='store_true',
                                   help='generate a sixteen-entry sampler array rooted at API unit 80')
    geometry_textures.add_argument('--geometry-shadow-gather-textures', action='store_true',
                                   help='generate linked five-stage depth comparisons through shadow gather')
    geometry_textures.add_argument('--geometry-compressed-textures', action='store_true',
                                   help='generate five-stage sampling, fetch and size queries for compressed mip views')
    geometry_textures.add_argument('--geometry-projective-textures', action='store_true',
                                   help='generate five-stage 2D projective sampling with a uniform-derived divisor')
    geometry_textures.add_argument('--geometry-projective-shadow-textures', action='store_true',
                                   help='generate five-stage projection of 2D coordinates and depth references')
    geometry_textures.add_argument('--geometry-volume-textures', action='store_true',
                                   help='generate five-stage projective sampling of a 3D mip')
    geometry_textures.add_argument('--geometry-volume-offsets', action='store_const', const='offset',
                                   dest='geometry_volume_textures',
                                   help='offset all three axes of the projected 3D mip in each stage')
    geometry_textures.add_argument('--geometry-volume-gradients', action='store_const', const='gradient',
                                   dest='geometry_volume_textures',
                                   help='select the projected 3D mip by an explicit R gradient in VS and FS')
    ap.add_argument('--geometry-compressed-format-matrix', action='store_true',
                    help='record all sampled components in the original compressed-draw outputs')
    geometry_textures.add_argument('--geometry-indexed-blend', nargs='?', const='unsigned', choices=('unsigned', 'signed'),
                                   help='generate original fragment exports for float, sRGB and integer MRT')
    geometry_textures.add_argument('--geometry-advanced-blend', nargs='?', const='multiply', choices=ADVANCED_BLEND_EQUATIONS,
                                   help='generate an original equation-qualified float fragment output')
    ap.add_argument('--geometry-joint-sample-inputs', nargs='?', const='qualifiers', choices=('qualifiers', 'minimum'),
                    help='generate the advanced blend fixture for shader qualifiers or Gallium minimum sample shading')
    ap.add_argument('--geometry-patch-endpoints', action='store_true',
                    help='generate the original TES endpoint and source mutation shaders')
    ap.add_argument('--geometry-full-input-patch', action='store_true',
                    help='generate all 64 original VS outputs per TCS input vertex')
    ap.add_argument('--geometry-tessellation-mode', choices=tuple(TESSELLATION_SPACING),
                    help='generate original tessellation levels, coordinates, clipping or bounds')
    ap.add_argument('--five-chain-handoff',action='store_true',help='export and bind the original five-stage description, geometry handoff and all 65 uniform views')

    ap.add_argument('--reuse-objects',action='store_true',help='reuse only private objects with exact argv/object/MMD-input SHA receipts from an earlier active build');ap.add_argument('--sanitize',action='store_true');ap.add_argument('--negative-controls',action='store_true');a=ap.parse_args()
    if a.public_gl_vertex_producer:
        a.joint_geometry_producer = True
    if a.joint_geometry_producer and (a.geometry_handoff or a.five_chain_only or a.five_chain_handoff or a.negative_controls):
        ap.error('--joint-geometry-producer is a separate build')
    if a.geometry_vertex_mutation and not a.joint_geometry_producer:
        ap.error('--geometry-vertex-mutation requires --joint-geometry-producer')
    if a.geometry_full_patch and not a.joint_geometry_producer:
        ap.error('--geometry-full-patch requires --joint-geometry-producer')
    if a.geometry_mixed_patch and not a.joint_geometry_producer:
        ap.error('--geometry-mixed-patch requires --joint-geometry-producer')
    if a.geometry_patch_endpoints and not (a.geometry_full_patch or a.geometry_mixed_patch):
        ap.error('--geometry-patch-endpoints requires a geometry patch capacity recipe')
    if a.geometry_full_input_patch and not a.geometry_patch_endpoints:
        ap.error('--geometry-full-input-patch requires --geometry-patch-endpoints')
    if a.geometry_tessellation_mode and not (a.geometry_patch_endpoints and a.geometry_pixel_mask):
        ap.error('--geometry-tessellation-mode requires patch endpoints and the pixel mask fixture')
    if a.geometry_pixel_mask and not a.joint_geometry_producer:
        ap.error('--geometry-pixel-mask requires --joint-geometry-producer')
    if a.geometry_pixel_mask and (a.geometry_vertex_mutation or a.geometry_uniform_rebind):
        ap.error('--geometry-pixel-mask conflicts with vertex mutation and uniform rebinding')
    if a.geometry_varying_capacity and not (
            a.joint_geometry_producer and a.geometry_pixel_mask and a.geometry_attribute_capacity and
            not (a.geometry_feedback or a.geometry_full_patch or a.geometry_mixed_patch)):
        ap.error('--geometry-varying-capacity requires the joint geometry pixel mask and attribute fixture')
    if a.geometry_uniform_rebind and not a.joint_geometry_producer:
        ap.error('--geometry-uniform-rebind requires --joint-geometry-producer')
    if a.geometry_stage_precision and not a.geometry_buffer_textures:
        ap.error('--geometry-stage-precision requires --geometry-buffer-textures')
    if a.geometry_attribute_capacity and not a.joint_geometry_producer:
        ap.error('--geometry-attribute-capacity requires --joint-geometry-producer')
    if a.geometry_attribute_capacity and a.geometry_vertex_mutation:
        ap.error('--geometry-attribute-capacity conflicts with --geometry-vertex-mutation')
    if a.geometry_feedback and not a.joint_geometry_producer:
        ap.error('--geometry-feedback requires --joint-geometry-producer')
    if a.geometry_compressed_format_matrix and not a.geometry_compressed_textures:
        ap.error('--geometry-compressed-format-matrix requires --geometry-compressed-textures')
    if a.geometry_joint_sample_inputs and not a.geometry_advanced_blend:
        ap.error('--geometry-joint-sample-inputs requires --geometry-advanced-blend')
    if (a.geometry_checked_textures or a.geometry_buffer_textures or a.geometry_gather_textures or
        a.geometry_layered_textures or a.geometry_texture_extents or a.geometry_volume_extent or
        a.geometry_multisample_textures or a.geometry_border_textures or
        a.geometry_sampler_arrays or a.geometry_shadow_gather_textures or a.geometry_compressed_textures or
        a.geometry_projective_textures or a.geometry_volume_textures or a.geometry_projective_shadow_textures or
        a.geometry_indexed_blend or a.geometry_advanced_blend) and (
            not a.joint_geometry_producer or not a.geometry_pixel_mask or
            a.geometry_feedback or a.geometry_full_patch or a.geometry_mixed_patch or a.geometry_uniform_rebind or
            a.geometry_vertex_mutation or (a.geometry_attribute_capacity and not a.geometry_sampler_arrays)):
        ap.error('the geometry texture and blend cases require the standard joint geometry pixel mask producer')
    if a.rendered_attachment_compute and not a.joint_geometry_producer:
        ap.error('--rendered-attachment-compute requires --joint-geometry-producer')
    if a.gpu_indirect_draw_compute and (not a.public_gl_vertex_producer or a.rendered_attachment_compute):
        ap.error('--gpu-indirect-draw-compute requires the standalone public GL producer')
    compute_host = a.rendered_attachment_compute or a.gpu_indirect_draw_compute
    if a.five_chain_handoff:a.five_chain_only=True
    out=a.build.resolve();out.mkdir(parents=True,exist_ok=a.reuse_objects)
    mesa=Path(os.environ['OPENGPU_MESA_DIR']).resolve();mb=Path(os.environ['OPENGPU_MESA_BUILD']).resolve()
    drm=Path(os.environ['OPENGPU_DRM_INCLUDE']).absolute();gpu=mesa.parents[1];libraries=drm.parent/'lib'
    gl_libraries = tuple(mb / name for name in (
        'src/mesa/libmesa.a', 'src/util/libmesa_util_sse41.a',
        'src/mapi/shared-glapi/libglapi.so.0.0.0', 'src/mapi/es2api/libGLESv2.so.2.0.0',
    )) if a.public_gl_vertex_producer else ()
    compute_tracker = (mb / 'src/mesa/libmesa.a.p/state_tracker_st_atom_storagebuf.c.o',) if a.rendered_attachment_compute else ()

    def external_inputs():
        inputs = snapshot(mesa, mb, libraries, drm, gpu)
        for path in (*gl_libraries, *compute_tracker):
            resolved = path.resolve(strict=True)
            assert resolved.is_relative_to(mb) and resolved.is_file()
            inputs[str(path)] = [str(resolved), sha256(resolved)]
        return inputs

    external = external_inputs()
    # All actual quoted GPU inputs including .inc, Python, three public schemas
    # are fixed BEFORE compilation. Actual MMD must be a subset, not posthoc.
    bound={str(p.resolve()):sha256(p) for root in ('userspace','driver','scripts','docs/abi')
           for p in (ROOT/root).rglob('*') if p.is_file() and not p.is_symlink() and
           p.suffix in ('.c','.cpp','.h','.inc','.patch','.py','.json','.vert','.frag','.tesc','.tese','.geom','.glsl','.comp')}
    private={};commands=[];objects=[]
    def unchanged():
        assert all(sha256(Path(p))==h for p,h in {**bound,**private}.items())
    def run(argv,label,expected=0,failure=None):
        argv=list(map(str,argv));unchanged()
        if '-c' in argv:
            src=Path(argv[argv.index('-c')+1]).resolve(strict=True)
            assert str(src) in bound or str(src) in private or str(src) in external
        cache=out/(label+'.compile-inputs.json')
        if a.reuse_objects and '-c' in argv and cache.is_file():
            saved=json.loads(cache.read_text())
            if saved.get('compilerInputs')==compiler_inputs and saved['argv']==argv and all(Path(p).is_file() and sha256(Path(p))==h for p,h in saved['files'].items()):
                private.update(saved['outputs']);unchanged()
                commands.append(dict(argv=argv,cwd=str(out),label=label,reusedExactInputs=True))
                return
        commands.append(dict(argv=argv,cwd=str(out),label=label));(out/'commands.json').write_text(json.dumps(commands)+'\n')
        started=time.monotonic()
        with (out/(label+'.log')).open('w') as f:
            p=subprocess.Popen(argv,cwd=out,stdout=f,stderr=subprocess.STDOUT,start_new_session=True)
            try:code=p.wait(timeout=180)
            finally:stop_group(p)
        commands[-1]['seconds']=round(time.monotonic()-started,3)
        commands[-1]['exitCode']=code
        (out/'commands.json').write_text(json.dumps(commands)+'\n')
        unchanged()
        if failure:
            log=(out/(label+'.log')).read_text()
            assert code and re.search(r'assertion.*failed',log,re.I|re.S) and re.search(failure,log),(label,code,log[-6000:])
        elif code!=expected:raise RuntimeError(f'{label}: exit {code}, expected {expected}\n'+(out/(label+'.log')).read_text()[-6000:])
        if a.geometry_handoff and not code and Path(argv[0]).name=='native-five' and int(argv[-1])!=2:
            _,exported=check_geometry_handoff(Path(argv[6]));private.update(exported)
        if a.five_chain_handoff and not code and Path(argv[0]).name=='native-five' and int(argv[-1])==0:
            _,exported=check_five_chain_handoff(Path(argv[6]));private.update(exported)
        if not code and '-o' in argv:
            target=Path(argv[argv.index('-o')+1]);private[str(target)]=sha256(target)
            if '-MF' in argv:
                dep=Path(argv[argv.index('-MF')+1]);private[str(dep)]=sha256(dep)
                inputs={}
                for name in shlex.split(dep.read_text().replace('\\\n','').split(':',1)[1]):
                    path=Path(name).resolve(strict=True);inputs[str(path)]=sha256(path)
                    assert str(path) in bound or str(path) in private or str(path) in external
                outputs={str(target):sha256(target),str(dep):sha256(dep)}
                cache.write_text(json.dumps(dict(argv=argv,files={**inputs,**outputs},outputs=outputs,compilerInputs=compiler_inputs))+'\n')
    def generated(path,text):path.write_text(text);private[str(path)]=sha256(path)
    cc,cxx=(shlex.split(os.environ.get(k,v)) for k,v in (('CC','cc'),('CXX','c++')))
    compiler_inputs={str(Path(shutil.which(command[0]) or command[0]).resolve(strict=True)):sha256(Path(shutil.which(command[0]) or command[0]).resolve(strict=True)) for command in (cc,cxx)}
    bound.update(compiler_inputs)
    database=json.loads((mb/'compile_commands.json').read_text());san=['-fsanitize=address,undefined','-fno-omit-frame-pointer'] if a.sanitize else []
    def flags(unit):
        src=mesa/'src'/unit;e=next(e for e in database if (Path(e['directory'])/e['file']).resolve()==src)
        raw=e.get('arguments') or shlex.split(e['command']);r=[];skip=False
        for v in raw[1:]:
            if skip:skip=False;continue
            if v in ('-o','-MF','-MT','-MQ'):skip=True;continue
            if v in ('-c','-MD','-MMD'):continue
            if not v.startswith('-') and (Path(e['directory'])/v).resolve()==src:continue
            if v.startswith('-I') and not Path(v[2:]).is_absolute():v='-I'+str((Path(e['directory'])/v[2:]).resolve())
            r.append(v)
        return r
    if not a.public_gl_vertex_producer or a.gpu_indirect_draw_compute:
        base=(mesa/'src/compiler/glsl/standalone.cpp').read_text();anchor='   if (options->lower_precision) {';assert base.count(anchor)==1
        limits = '   opengpu_tess_frontend_limits(ctx);\n'
        declaration = ''
        if a.joint_geometry_producer:
            declaration += 'void opengpu_fragment_buffer_compiler_limits(gl_context *);\n'
            limits += '   ctx->Extensions.OES_sample_variables = true;\n   opengpu_fragment_buffer_compiler_limits(ctx);\n'
        if a.rendered_attachment_compute:
            declaration += 'void opengpu_rendered_compute_compiler_limits(gl_context *);\n'
            limits += '   opengpu_rendered_compute_compiler_limits(ctx);\n'
        if a.gpu_indirect_draw_compute:
            declaration = 'void opengpu_compute_frontend_compiler_limits(gl_context *);\n'
            limits = '   opengpu_compute_frontend_compiler_limits(ctx);\n'
        base=base.replace(anchor,limits+'\n'+anchor)
        generated(out/'standalone.cpp','#include "main/mtypes.h"\nextern "C" void opengpu_tess_frontend_limits(gl_context *);\n'
                  + declaration + base)
    if a.joint_geometry_producer:
        runpy.run_path(str(ROOT / 'scripts/test_native_mmio_capture.py'))['write_bodies'](out)
        for path in out.glob('*_under_test.inc'):
            private[str(path)] = sha256(path)
    inc=['-I'+str(p) for p in (out,ROOT/'userspace/gallium',ROOT/'userspace/tests',ROOT/'userspace',ROOT/'driver',drm,
         mesa/'src/gallium/include',mesa/'src/gallium/auxiliary',mesa/'src',mesa/'include',mesa/'src/compiler/nir',mb/'src/compiler/nir')]
    from owner_resource_contract import SAMPLE_WORDS
    aux=[(0,0x47550002),(0x60,sum(1<<b for b in (6,22,23,25,29))|128<<8),(0x68,0x160),(0x320,1048576),(0x158,0x02020810)]
    profile=[(w['address'],w['value']) for w in SAMPLE_WORDS]+aux
    generated(out/'native_graphics_v2_profile.inc','/* Explicit synthetic CPU observations, NOT device discovery. */\nstatic const struct opengpu_native_sample_word cpu_profile[117]={\n'+''.join('{%du,%du},\n'%p for p in profile)+'};\n')
    mesa_units = (*MESA_UNITS, 'compiler/nir/nir_lower_io.c')
    compute_compiler_objects = []
    stream_output_unit = 'mesa/state_tracker/st_program.c'
    if a.joint_geometry_producer:
        mesa_units += (stream_output_unit,)
    if a.public_gl_vertex_producer:
        mesa_units = MESA_UNITS if a.gpu_indirect_draw_compute else ()
    for unit in mesa_units:
        src=out/'standalone.cpp' if unit==MESA_UNITS[0] else mesa/'src'/unit
        if unit == stream_output_unit:
            # Use Mesa's linked stream-output translator without linking the
            # unrelated state tracker entry points and the live upload manager.
            body = src.read_text()
            begin = body.index('void\nst_translate_stream_output_info(')
            end = body.index('\n}\n', begin) + 3
            src = out / 'st_stream_output.c'
            generated(src, '#include <string.h>\n#include "main/mtypes.h"\n'
                           '#include "state_tracker/st_program.h"\n' + body[begin:end])
        obj=out/(unit.replace('/','_')+'.o')
        pic = ['-fPIC'] if a.gpu_indirect_draw_compute else []
        run((cxx if src.suffix=='.cpp' else cc)+flags(unit)+['-UNDEBUG','-ffunction-sections','-fdata-sections']+san+pic+
            ['-MMD','-MF',obj.with_suffix('.d'),'-c',src,'-o',obj],obj.stem)
        (compute_compiler_objects if a.gpu_indirect_draw_compute else objects).append(obj)
    if a.public_gl_vertex_producer:
        overlay = out / 'mesa-gles'
        apply_gles_uniform_patch(mesa, overlay=overlay)
        for relative in OVERLAY_SOURCES:
            src = overlay / relative
            private[str(src)] = sha256(src)
        for relative in OVERLAY_SOURCES:
            if relative.suffix not in ('.c', '.cpp'):
                continue
            src = overlay / relative
            obj = out / (relative.stem + '.o')
            compiler = cxx if relative.suffix == '.cpp' else cc
            fixture = ['-DOPENGPU_TEST_GSS6'] if relative.name == 'st_extensions.c' else []
            run(compiler + fixture + flags(relative.relative_to('src')) + ['-I' + str(mesa / relative.parent), '-UNDEBUG',
                '-ffunction-sections', '-fdata-sections'] + san +
                ['-MMD', '-MF', obj.with_suffix('.d'), '-c', src, '-o', obj], obj.stem)
            objects.append(obj)
    primitive_units=('userspace/pipe_opengpu.c','userspace/opengpu.c')
    common=['-std=c11','-O1','-UNDEBUG','-DHAVE_ENDIAN_H','-D_POSIX_C_SOURCE=200809L','-Wall','-Wextra','-Werror',
            '-Wno-unused-parameter','-Wno-unused-function','-Wno-sign-compare','-ffunction-sections','-fdata-sections']
    links={}
    gpu_units = GEOMETRY_UNITS if a.joint_geometry_producer else GPU_UNITS
    compute_fixture = []
    compute_fixture_objects = []
    if compute_host:
        gpu_units += ('userspace/tests/cs_glsl_frontend.cpp',)
    if compute_host or a.public_gl_vertex_producer:
        kernel = out / 'compute-kernel'
        kernel.mkdir(exist_ok=a.reuse_objects)
        from test_compute_host import write_bodies
        write_bodies(kernel)
        for path in kernel.glob('*.inc'):
            private[str(path)] = sha256(path)
        obj = out / 'rendered-compute-kernel.o'
        compute_fixture_objects.append(obj)
        extra = ['-I' + str(path) for path in (kernel, ROOT/'driver/tests/compute_submit_stubs',
                                               ROOT/'driver/tests/mmu_stubs', ROOT/'driver')]
        run(cc + common + extra + san + ['-fPIC', '-MMD', '-MF', obj.with_suffix('.d'), '-c',
            ROOT/'driver/tests/opengpu_compute_host_fixture.c', '-o', obj], 'compile-rendered-compute-kernel')
        # The two host fixtures each compile private copies of Linux helpers.
        # Only the compute fixture entry points are visible in the producer.
        exports = out / 'compute-fixture.exports'
        generated(exports, '{ global: compute_host_*; local: *; };\n')
        library = out / 'libopengpu-compute-fixture.so'
        run(cc + san + ['-shared', '-Wl,--version-script=' + str(exports),
            '-Wl,-soname,' + library.name, obj, '-o', library], 'link-rendered-compute-kernel')
        compute_fixture = [library, '-Wl,-rpath,$ORIGIN']
    if a.public_gl_vertex_producer:
        gpu_units = tuple(unit for unit in gpu_units if unit != 'userspace/tests/graphics_uniform_frontend.cpp')
    for unit in gpu_units:
        obj=out/(Path(unit).stem+'.o');cpp=unit.endswith('.cpp')
        extra=['-D'+n+'=cs_fixture_'+n for n in ('ioctl','mmap','munmap','dup','close')] if unit in primitive_units else []
        if a.joint_geometry_producer:
            extra += ['-DOPENGPU_GALLIUM_JOINT_GEOMETRY=1']
        if a.rendered_attachment_compute:
            extra += ['-DOPENGPU_TEST_RENDERED_ATTACHMENT_COMPUTE=1', '-I' + str(ROOT/'driver/tests')]
        if a.gpu_indirect_draw_compute:
            extra += ['-DOPENGPU_TEST_GPU_INDIRECT_DRAW=1', '-I' + str(ROOT/'driver/tests')]
        if compute_host and unit == 'userspace/tests/cs_glsl_frontend.cpp':
            extra += ['-Dopengpu_frontend_compiler_limits=opengpu_compute_frontend_compiler_limits']
        if a.public_gl_vertex_producer and unit == 'userspace/tests/native_joint_geometry_mesa_flow.c':
            extra += ['-DOPENGPU_TEST_GL_VERTEX_RESOURCES=1', '-I' + str(ROOT/'driver/tests')]
            # Match the patched state tracker prototypes used by this producer.
            extra += ['-I' + str(overlay / STATE_TRACKER.parent)]
            extra += [flag for flag in flags('mesa/state_tracker/st_context.c') if flag.startswith(('-I', '-DHAVE_'))]
        if unit == GEOMETRY_KERNEL:
            extra += ['-DOPENGPU_MESA_JOINT_GEOMETRY=1', '-I' + str(ROOT / 'driver/tests')]
            extra += ['-I' + str(ROOT / 'driver/tests' / directory)
                      for directory in ('private_snapshot_stubs', 'mmu_stubs', 'compute_submit_stubs')]
            if AMPLIFICATION_LEVELS.get(a.geometry_tessellation_mode) == 64:
                # The quad recipe publishes 8192 GS primitives before clipping.
                extra += ['-DOPENGPU_TEST_GEOMETRY_DRAW_CYCLES=1000000000']
        if (a.geometry_handoff or a.five_chain_handoff) and unit=='userspace/tests/native_five_resources.c':extra+=['-DOPENGPU_TEST_GEOMETRY_HANDOFF=1']
        if a.five_chain_handoff and unit=='userspace/tests/native_five_resources.c':extra+=['-DOPENGPU_TEST_FIVE_CHAIN_HANDOFF=1']
        compiler_flags = common
        if cpp:
            compiler_flags = flags(MESA_UNITS[0])+['-UNDEBUG','-Wall','-Wextra','-Werror','-Wno-unused-parameter']
        elif unit == 'userspace/gallium/opengpu_native_five_stage.c':
            compiler_flags = flags('compiler/nir/nir_lower_io.c') + common
        private_compiler = a.gpu_indirect_draw_compute and unit == 'userspace/tests/cs_glsl_frontend.cpp'
        if private_compiler:
            extra += ['-fPIC', '-fvisibility=default']
        run((cxx if cpp else cc)+compiler_flags+extra+inc+san+
            ['-MMD','-MF',obj.with_suffix('.d'),'-c',ROOT/unit,'-o',obj],obj.stem)
        (compute_compiler_objects if private_compiler else objects).append(obj)
    if compute_compiler_objects:
        # Standalone Mesa scaffolding exports names also used by the live GL
        # state tracker. Keep its symbols private to the offline compiler.
        exports = out / 'compute-compiler.exports'
        generated(exports, '{ global: cs_frontend_compile_buffers; cs_frontend_destroy; '
                  'cs_frontend_shared_bytes; cs_frontend_storage_binding; cs_frontend_tokens; local: *; };\n')
        library = out / 'libopengpu-compute-compiler.so'
        run(cxx + san + ['-shared', '-Wl,-z,defs', '-Wl,--gc-sections', '-Wl,--version-script=' + str(exports),
            '-Wl,-soname,' + library.name, '-o', library] + compute_compiler_objects +
            ['-Wl,--start-group'] + [mb / p for p in MESA_LIBRARIES] + ['-Wl,--end-group'] +
            shlex.split(os.environ['OPENGPU_MESA_LINK_LIBS']) + ['-ldl', '-lm', '-pthread'],
            'link-indirect-compute-compiler')
        compute_fixture.append(library)
    binary = out / ('native-gl-vertex' if a.public_gl_vertex_producer else
                    'native-five-geometry' if a.joint_geometry_producer else 'native-five')
    link_flags = [] if a.public_gl_vertex_producer else ['-rdynamic']
    mesa_objects = [] if a.public_gl_vertex_producer else [mb/'src/mesa/libmesa.a.p/state_tracker_st_atom_constbuf.c.o']
    mesa_objects.extend(compute_tracker)
    link = (cxx + san + link_flags + ['-Wl,--gc-sections'] + objects + mesa_objects +
            ['-Wl,--start-group'] + [mb / p for p in MESA_LIBRARIES] + list(gl_libraries) + compute_fixture +
            ['-Wl,--end-group'] + shlex.split(os.environ['OPENGPU_MESA_LINK_LIBS']) +
            ['-ldl', '-lm', '-pthread', '-o', binary])
    run(link,'link')
    dependencies=set()
    for dep in (obj.with_suffix('.d') for obj in objects + compute_compiler_objects + compute_fixture_objects):
        for name in shlex.split(dep.read_text().replace('\\\n',' ').split(':',1)[1]):
            path=Path(name).resolve(strict=True);dependencies.add(path)
            assert str(path) in bound or str(path) in private or str(path) in external,'unbound MMD '+str(path)
    assert external_inputs() == external
    unchanged()
    if a.public_gl_vertex_producer:
        print(f'Public Mesa GL producer compiled with {len(objects)} objects and '
              f'{len(dependencies)} bound dependencies.', flush=True)
        return
    sources=out/'sources';sources.mkdir(exist_ok=a.reuse_objects)
    if a.joint_geometry_producer:
        write_geometry_sources(sources, vertex_mutation=a.geometry_vertex_mutation,
                               full_patch=a.geometry_full_patch, mixed_patch=a.geometry_mixed_patch,
                               pixel_mask=a.geometry_pixel_mask, feedback=a.geometry_feedback,
                               attribute_capacity=a.geometry_attribute_capacity, uniform_rebind=a.geometry_uniform_rebind,
                               patch_endpoints=a.geometry_patch_endpoints,
                               tessellation_mode=a.geometry_tessellation_mode, full_input_patch=a.geometry_full_input_patch,
                               checked_textures=a.geometry_checked_textures, buffer_textures=a.geometry_buffer_textures,
                               gather_textures=a.geometry_gather_textures, layered_textures=a.geometry_layered_textures,
                               texture_extents=a.geometry_texture_extents, volume_extent=a.geometry_volume_extent,
                               multisample_textures=a.geometry_multisample_textures, border_textures=a.geometry_border_textures,
                               sampler_arrays=a.geometry_sampler_arrays,
                               shadow_gather_textures=a.geometry_shadow_gather_textures,
                               compressed_textures=a.geometry_compressed_textures,
                               compressed_format_matrix=a.geometry_compressed_format_matrix,
                               indexed_blend=a.geometry_indexed_blend, advanced_blend=a.geometry_advanced_blend,
                               projective_textures=a.geometry_projective_textures, volume_textures=a.geometry_volume_textures,
                               projective_shadow_textures=a.geometry_projective_shadow_textures,
                               varying_capacity=a.geometry_varying_capacity,
                               joint_sample_inputs=a.geometry_joint_sample_inputs,
                               stage_precision=a.geometry_stage_precision)
        inputs = {Path(name).relative_to(ROOT).as_posix(): digest
                  for name, digest in bound.items() if Path(name).is_relative_to(ROOT)}
        receipt = dict(schema='opengpu-mesa-joint-geometry-producer-build-v1', sanitize=a.sanitize,
                       executable_sha256=sha256(binary), sources=inputs,
                       essl={path.name: sha256(path) for path in sorted(sources.iterdir())})
        (out / 'producer-build.json').write_text(json.dumps(receipt) + '\n')
        print(f'Original Mesa geometry producer compiled with {len(objects)} objects and '
              f'{len(dependencies)} bound dependencies.', flush=True)
        return

    for sample in ((False,) if a.five_chain_only else (False,True)):
        name='full7' if sample else 'full5';write_sources(sources,name,sample)
        for path in sources.iterdir():private[str(path)]=sha256(path)
        for suffix in ('.ognsf','.vs.words','.tcs.words','.tes.words','.gs.words','.fs.words'):
            (out/(name+suffix)).unlink(missing_ok=True)
        run([binary,*[sources/(name+'.'+suffix) for suffix in ('vert','tesc','tese','geom','frag')],out/name,int(sample)],'actual-'+name)
        for suffix in ('.ognsf','.vs.words','.tcs.words','.tes.words','.gs.words','.fs.words'):
            path=out/(name+suffix);private[str(path)]=sha256(path)
    if not a.five_chain_only:
        write_sources(sources,'pixel-inputs',False)
        fragment=sources/'pixel-inputs.frag'
        generated(fragment,fragment.read_text().replace('color1=color0;', 'color0^=uvec4(uint(gl_HelperInvocation)^uint(gl_SampleMaskIn[0]));color1=color0;'))
        for path in sources.iterdir():private[str(path)]=sha256(path)
        for suffix in ('.ognsf','.vs.words','.tcs.words','.tes.words','.gs.words','.fs.words'):(out/('pixel-inputs'+suffix)).unlink(missing_ok=True)
        run([binary,*[sources/('pixel-inputs.'+s) for s in ('vert','tesc','tese','geom','frag')],out/'pixel-inputs',0],'actual-pixel-inputs-without-planes')
        for suffix in ('.ognsf','.vs.words','.tcs.words','.tes.words','.gs.words','.fs.words'):
            path=out/('pixel-inputs'+suffix);private[str(path)]=sha256(path)
    write_sources(sources,'pointcoord',False)
    fragment=sources/'pointcoord.frag';geometry=sources/'pointcoord.geom'
    generated(fragment,fragment.read_text().replace('color1=color0;', 'color0^=uvec4(floatBitsToUint(gl_PointCoord.x)^floatBitsToUint(gl_PointCoord.y));color1=color0;'))
    generated(geometry,geometry.read_text().replace('layout(line_strip,max_vertices=2)', 'layout(points,max_vertices=2)'))
    for path in sources.iterdir():private[str(path)]=sha256(path)
    for suffix in ('.ognsf','.vs.words','.tcs.words','.tes.words','.gs.words','.fs.words'):(out/('pointcoord'+suffix)).unlink(missing_ok=True)
    run([binary,*[sources/('pointcoord.'+s) for s in ('vert','tesc','tese','geom','frag')],out/'pointcoord',0],'actual-pointcoord-without-planes')
    for suffix in ('.ognsf','.vs.words','.tcs.words','.tes.words','.gs.words','.fs.words'):
        path=out/('pointcoord'+suffix);private[str(path)]=sha256(path)
    if not a.five_chain_only:
        for name,mode in (('centroid',3),('depth',4)):
            write_sources(sources,name,False)
            fragment=sources/(name+'.frag');geometry=sources/(name+'.geom')
            if name=='centroid':
                generated(geometry,geometry.read_text().replace('flat out uvec4 forwarded;', 'out vec4 forwarded;').replace('forwarded=values[0]^uvec4(sum);','forwarded=uintBitsToFloat(values[0]^uvec4(sum));'))
                generated(fragment,fragment.read_text().replace('flat in uvec4 forwarded;', 'centroid in vec4 forwarded;').replace('color0=forwarded^', 'color0=floatBitsToUint(forwarded)^'))
            else:generated(fragment,fragment.read_text().replace('color1=color0;', 'gl_FragDepth=0.5;color1=color0;'))
            for path in sources.iterdir():private[str(path)]=sha256(path)
            for suffix in ('.ognsf','.vs.words','.tcs.words','.tes.words','.gs.words','.fs.words'):(out/(name+suffix)).unlink(missing_ok=True)
            run([binary,*[sources/(name+'.'+s) for s in ('vert','tesc','tese','geom','frag')],out/name,mode],'actual-'+name)
            for suffix in ('.ognsf','.vs.words','.tcs.words','.tes.words','.gs.words','.fs.words'):
                path=out/(name+suffix);private[str(path)]=sha256(path)
        write_sources(sources,'pixel-mask',False)
        fragment=sources/'pixel-mask.frag'
        generated(fragment,fragment.read_text().replace('color1=color0;', 'color0^=uvec4(uint(gl_HelperInvocation));gl_SampleMask[0]=gl_SampleMaskIn[0];color1=color0;'))
        for path in sources.iterdir():private[str(path)]=sha256(path)
        run([binary,*[sources/('pixel-mask.'+s) for s in ('vert','tesc','tese','geom','frag')],out/'pixel-mask',2],'original-pixel-mask-rejected')
        for suffix in ('.ognsf','.vs.words','.tcs.words','.tes.words','.gs.words','.fs.words'):(out/('pixel-mask-enabled'+suffix)).unlink(missing_ok=True)
        run([binary,*[sources/('pixel-mask.'+s) for s in ('vert','tesc','tese','geom','frag')],out/'pixel-mask-enabled',5],'explicit-pixel-mask-ABI10')
        for suffix in ('.ognsf','.vs.words','.tcs.words','.tes.words','.gs.words','.fs.words'):
            path=out/('pixel-mask-enabled'+suffix);private[str(path)]=sha256(path)
    if a.negative_controls:
        controls=(
          ('gs-default-retention','userspace/gallium/opengpu_native_five_constants.c',
           'v->refs++;\n                    b->slots[s][k] = v;',
           'if (s != 3 || k) v->refs++;\n                    b->slots[s][k] = v;',r'GS_DEFAULT_LEASE_LOST'),
          ('evaluation-component-map','userspace/gallium/opengpu_native_five_program.c',
           'component=c.vertex[slot].base+bits(c.vertex[slot].mask&((1u<<ch)-1));','component=0;',r'd\.evaluation_components\[4\]\.component\s*==\s*4'),
          ('geometry-layer-load','userspace/gallium/opengpu_native_uniform_emit.c',
           'arrays[c]=b->v2->requires_geometry_owner?9+4*b->layout.varyings:~0u;', 'arrays[c]=~0u;',r'found_layer'),
        )
        for name,unit,old,new,expected in controls:
            text=(ROOT/unit).read_text();assert text.count(old)==1,(name,text.count(old))
            changed=out/(name+'.c');generated(changed,text.replace(old,new))
            original=out/(Path(unit).stem+'.o')
            record=next(c for c in commands if c['label']==Path(unit).stem)
            argv=list(record['argv']);obj=out/(name+'.o')
            argv[argv.index('-c')+1]=changed;argv[argv.index('-o')+1]=obj;argv[argv.index('-MF')+1]=out/(name+'.d')
            run(argv,'compile-'+name)
            executable=out/name;argv=list(link);argv[argv.index(original)]=obj;argv[argv.index('-o')+1]=executable
            run(argv,'link-'+name)
            run([executable,*[sources/('full5.'+s) for s in ('vert','tesc','tese','geom','frag')],out/('rejected-'+name),0],name,failure=expected)
    unchanged();assert snapshot(mesa,mb,libraries,drm,gpu)==external
    print('NATIVE_FIVE_CPU retained65refs code5 PASS; actualMMD='+str(len(dependencies))+' GPU=false submit=false',flush=True)


def write_sources(out,name,sample,*,full_input_patch=False):
    for stage,suffix in enumerate(('vert','tesc','tese','geom','frag')):
        text='#version 320 es\nprecision highp float;precision highp int;\n'
        text+='uniform uvec4 defaults[256];\n'
        for i in range(12):
            binding=stage*12+i if stage<4 else 60+i
            text+=f'layout(std140,binding={binding}) uniform B{stage}_{i}{{uvec4 data[1024];}} block{i};\n'
        if stage==0:text+='layout(location=0) in vec4 position;layout(location=15) out uvec4 payload;\n'
        elif stage==1:text+='layout(vertices=2) out;layout(location=15) in uvec4 payload[];layout(location=7) out uvec4 bridge[];\n'
        elif stage==2:text+='layout(isolines,equal_spacing) in;layout(location=7) in uvec4 bridge[];layout(location=13) flat out uvec4 values;\n'
        elif stage==3:text+='layout(lines) in;layout(line_strip,max_vertices=2) out;layout(location=13) flat in uvec4 values[];layout(location=15) flat out uvec4 forwarded;\n'
        else:text+='layout(location=15) flat in uvec4 forwarded;layout(location=0) out uvec4 color0;layout(location=1) out uvec4 color1;layout(location=2) out uvec4 color2;layout(location=3) out uvec4 color3;\n'
        if stage == 0 and full_input_patch:
            text += ''.join(f'layout(location={slot}) out uvec4 from_vertex{slot};\n' for slot in range(1, 15))
        text+='void main(){uint sum=defaults[0].x^defaults[255].w;\n'
        for i in range(12):
            if stage == 0 and full_input_patch:
                text += f'sum ^= block{i}.data[0].x;\n'
            else:
                text += f'sum=(sum*33u)^block{i}.data[0].x^block{i}.data[1023].w;\n'
        if stage==0:
            if full_input_patch:
                text += ''.join(f'from_vertex{slot}=uvec4(sum);\n' for slot in range(1, 15))
            text += 'gl_Position=position;payload=uvec4(sum);}'
        elif stage==1:text+='gl_out[gl_InvocationID].gl_Position=gl_in[gl_InvocationID].gl_Position;bridge[gl_InvocationID]=payload[gl_InvocationID]^uvec4(sum^uint(gl_PrimitiveID));gl_TessLevelOuter[gl_InvocationID]=1.;barrier();}'
        elif stage==2:text+='gl_Position=gl_in[0].gl_Position+vec4(gl_TessCoord.x,0.,0.,0.);values=bridge[0]^uvec4(sum^uint(gl_PrimitiveID));}'
        elif stage==3:text+='gl_Position=gl_in[0].gl_Position;forwarded=values[0]^uvec4(sum);gl_PrimitiveID=gl_PrimitiveIDIn;gl_Layer=0;EmitVertex();EndPrimitive();}'
        else:text+='color0=forwarded^uvec4(sum^uint(gl_PrimitiveID)^uint(gl_Layer)'+('^uint(gl_SampleID)' if sample else '')+');color1=color0;color2=color0;color3=color0;}'
        (out/(name+'.'+suffix)).write_text(text+'\n')

if __name__=='__main__':main()
