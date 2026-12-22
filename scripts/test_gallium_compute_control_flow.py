#!/usr/bin/env python3
"""Explicit CPU-only real ESSL/Mesa structured compute control-flow acceptance.

Uses the same real standalone/state-tracker/static-library builder as the
uniform fixture. Captures can also be consumed by the native CU replay.
"""


def write_fp32_source(out):
    from compute_owner_cases import FP32_CASE

    (out / (FP32_CASE + '.comp')).write_text('''#version 320 es
precision highp float;
precision highp int;
layout(local_size_x=8, local_size_y=4, local_size_z=4) in;
layout(std430, binding=0) buffer Output { uint words[]; } result;

void main()
{
    uint lane = gl_LocalInvocationIndex;
    uint first = 7u * lane;
    float x = float(int(lane) - 64) * 0.25;
    float y = float((lane & 7u) + 1u);
    float epsilon = y / 8192.0;
    float square = float(1u << (2u * (lane & 3u)));
    result.words[first] = floatBitsToUint(x + y);
    result.words[first + 1u] = floatBitsToUint(x / y);
    result.words[first + 2u] = floatBitsToUint(fma(1.0 + epsilon, 1.0 - epsilon, -1.0));
    result.words[first + 3u] = floatBitsToUint(min(max(-abs(x), -y), -0.25));
    result.words[first + 4u] = floatBitsToUint(sqrt(square) + inversesqrt(square));
    result.words[first + 5u] = (uint(int(-abs(x) - 0.25)) << 8u) | uint(clamp(x * 0.25, 0.0, 1.0) * 255.0);
    result.words[first + 6u] = uint(x >= y) | (uint(x < 0.0) << 1u) |
                              (uint(x == 0.0) << 2u) | (uint(x != y) << 3u);
}
''')


def write_fp32_edges_source(out):
    from compute_owner_cases import FP32_EDGES_CASE

    (out / (FP32_EDGES_CASE + '.comp')).write_text('''#version 320 es
precision highp float;
precision highp int;
layout(local_size_x=16) in;
layout(std430, binding=0) writeonly buffer Output { uint words[]; } result;
layout(std430, binding=1) readonly buffer Input { uint words[]; } sourceData;

void main()
{
    uint base = 3u * gl_LocalInvocationID.x;
    float a = uintBitsToFloat(sourceData.words[base]);
    float b = uintBitsToFloat(sourceData.words[base + 1u]);
    float c = uintBitsToFloat(sourceData.words[base + 2u]);
    float product = a * b;
    precise float separate = product + c;
    precise float fused = fma(a, b, c);
    result.words[base] = floatBitsToUint(product);
    result.words[base + 1u] = floatBitsToUint(separate);
    result.words[base + 2u] = floatBitsToUint(fused);
}
''')


def write_half_packing_source(out):
    from compute_owner_cases import HALF_PACKING_CASE

    (out / (HALF_PACKING_CASE + '.comp')).write_text('''#version 310 es
precision highp float;
precision highp int;
layout(local_size_x=16) in;
layout(std430, binding=0) writeonly buffer Output { uint words[]; } result;
layout(std430, binding=1) readonly buffer Input { uint words[]; } sourceData;

void main()
{
    uint first = 3u * gl_LocalInvocationID.x;
    vec2 values = uintBitsToFloat(uvec2(sourceData.words[first], sourceData.words[first + 1u]));
    uint pair = packHalf2x16(values);
    uvec2 unpacked = floatBitsToUint(unpackHalf2x16(sourceData.words[first + 2u]));
    result.words[first] = pair;
    result.words[first + 1u] = unpacked.x;
    result.words[first + 2u] = unpacked.y;
}
''')


def write_normalized_packing_sources(out):
    from compute_owner_cases import NORMALIZED_PACKING_FORMATS

    for case, (bits, signed) in NORMALIZED_PACKING_FORMATS.items():
        components = 32 // bits
        suffix = f'{"S" if signed else "U"}norm{components}x{bits}'
        swizzle = '.xy' if components == 2 else ''
        padding = ', vec2(0.0)' if components == 2 else ''
        (out / f'{case}.comp').write_text(f'''#version 310 es
precision highp float;
precision highp int;
layout(local_size_x=16) in;
layout(std430, binding=0) writeonly buffer Output {{ uint words[]; }} result;
layout(std430, binding=1) readonly buffer Input {{ uint words[]; }} sourceData;

void main()
{{
    uint first = 5u * gl_LocalInvocationID.x;
    vec4 values = uintBitsToFloat(uvec4(sourceData.words[first], sourceData.words[first + 1u],
                                      sourceData.words[first + 2u], sourceData.words[first + 3u]));
    result.words[first] = pack{suffix}(values{swizzle});
    uvec4 unpacked = floatBitsToUint(vec4(unpack{suffix}(sourceData.words[first + 4u]){padding}));
    result.words[first + 1u] = unpacked.x;
    result.words[first + 2u] = unpacked.y;
    result.words[first + 3u] = unpacked.z;
    result.words[first + 4u] = unpacked.w;
}}
''')


def write_bitfield_sources(out):
    from compute_owner_cases import BITFIELD_CASES

    expressions = {
        'bitfield-extract': ('bitfieldExtract(words, offset, width)',
                             'bitfieldExtract(ivec2(words), offset, width)'),
        'bitfield-insert': ('bitfieldInsert(words, words.yx, offset, width)',
                            'bitfieldInsert(ivec2(words), ivec2(words.yx), offset, width)'),
        'bitfield-reverse-count': ('bitfieldReverse(words)', 'bitCount(ivec2(words))'),
        'bitfield-find-lsb': ('findLSB(words)', 'findLSB(ivec2(words))'),
        'bitfield-find-msb': ('findMSB(words)', 'findMSB(ivec2(words))'),
    }
    for case in BITFIELD_CASES:
        lower, upper = expressions[case]
        (out / f'{case}.comp').write_text(f'''#version 310 es
precision highp int;
layout(local_size_x=16) in;
layout(std430, binding=0) writeonly buffer Output {{ uint words[]; }} result;
layout(std430, binding=1) readonly buffer Input {{ uint words[]; }} sourceData;

void main()
{{
    uint first = 4u * gl_LocalInvocationID.x;
    uvec2 words = uvec2(sourceData.words[first], sourceData.words[first + 1u]);
    int offset = int(sourceData.words[first + 2u]);
    int width = int(sourceData.words[first + 3u]);
    uvec4 values = uvec4(uvec2({lower}), uvec2({upper}));
    result.words[first] = values.x;
    result.words[first + 1u] = values.y;
    result.words[first + 2u] = values.z;
    result.words[first + 3u] = values.w;
}}
''')


def write_carry_borrow_source(out):
    from compute_owner_cases import CARRY_BORROW_CASE

    (out / f'{CARRY_BORROW_CASE}.comp').write_text('''#version 310 es
precision highp int;
layout(local_size_x=16) in;
layout(std430, binding=0) writeonly buffer Output { uint words[]; } result;
layout(std430, binding=1) readonly buffer Input { uint words[]; } sourceData;

void main()
{
    uint lane = gl_LocalInvocationID.x;
    uint inputBase = 4u * lane;
    uint outputBase = 8u * lane;
    uvec2 left = uvec2(sourceData.words[inputBase], sourceData.words[inputBase + 1u]);
    uvec2 right = uvec2(sourceData.words[inputBase + 2u], sourceData.words[inputBase + 3u]);
    uvec2 carry, borrow;
    uvec2 sum = uaddCarry(left, right, carry);
    uvec2 difference = usubBorrow(left, right, borrow);
    result.words[outputBase] = sum.x;
    result.words[outputBase + 1u] = sum.y;
    result.words[outputBase + 2u] = carry.x;
    result.words[outputBase + 3u] = carry.y;
    result.words[outputBase + 4u] = difference.x;
    result.words[outputBase + 5u] = difference.y;
    result.words[outputBase + 6u] = borrow.x;
    result.words[outputBase + 7u] = borrow.y;
}
''')


def write_integer_minmax_source(out):
    from compute_owner_cases import INTEGER_MINMAX_CASE

    (out / f'{INTEGER_MINMAX_CASE}.comp').write_text('''#version 310 es
precision highp int;
layout(local_size_x=16) in;
layout(std430, binding=0) writeonly buffer Output { uint words[]; } result;
layout(std430, binding=1) readonly buffer Input { uint words[]; } sourceData;

void main()
{
    uint lane = gl_LocalInvocationID.x;
    uint inputBase = 4u * lane;
    uint outputBase = 8u * lane;
    uvec2 a = uvec2(sourceData.words[inputBase], sourceData.words[inputBase + 1u]);
    uvec2 b = uvec2(sourceData.words[inputBase + 2u], sourceData.words[inputBase + 3u]);
    uvec2 unsignedMin = min(a, b);
    uvec2 unsignedMax = max(a, b);
    uvec2 signedMin = uvec2(min(ivec2(a), ivec2(b)));
    uvec2 signedMax = uvec2(max(ivec2(a), ivec2(b)));
    result.words[outputBase] = unsignedMin.x;
    result.words[outputBase + 1u] = unsignedMin.y;
    result.words[outputBase + 2u] = unsignedMax.x;
    result.words[outputBase + 3u] = unsignedMax.y;
    result.words[outputBase + 4u] = signedMin.x;
    result.words[outputBase + 5u] = signedMin.y;
    result.words[outputBase + 6u] = signedMax.x;
    result.words[outputBase + 7u] = signedMax.y;
}
''')


def write_integer_abs_sign_source(out):
    from compute_owner_cases import INTEGER_ABS_SIGN_CASE

    (out / f'{INTEGER_ABS_SIGN_CASE}.comp').write_text('''#version 310 es
precision highp int;
layout(local_size_x=16) in;
layout(std430, binding=0) writeonly buffer Output { ivec4 vectors[]; } result;
layout(std430, binding=1) readonly buffer Input { ivec4 vectors[]; } sourceData;

void main()
{
    uint lane = gl_LocalInvocationID.x;
    ivec4 value = sourceData.vectors[lane];
    // Clamp INT_MIN before taking its unrepresentable absolute value.
    result.vectors[2u * lane] = abs(max(value, ivec4(-2147483647)));
    result.vectors[2u * lane + 1u] = sign(value);
}
''')


def write_arithmetic_graphics_sources(out):
    # Reuse the integer-bitfields fixture's flat RGBA32UI interface.
    operands = 'uint x = 0x7ffffffdu + column; uint y = 0x80000001u - ((column & 1u) << 2u);\n    '
    write_integer_graphics_sources(out, 'integer-bitfields', {
        'carry-borrow': operands + '''uint carry, borrow;
    uint sum = uaddCarry(x, y, carry);
    uint difference = usubBorrow(x, y, borrow);
    color = uvec4(sum, carry, difference, borrow);''',
        'minmax': operands + '''color = uvec4(min(x, y), max(x, y),
                  uint(min(int(x), int(y))), uint(max(int(x), int(y))));''',
        'abs-sign': '''ivec2 values = ivec2(int(column)) - ivec2(3, 1);
    color = uvec4(abs(values), sign(values));''',
    })


def write_bitfield_graphics_sources(out):
    from compute_owner_cases import GRAPHICS_BITFIELD_CASES

    bodies = {
        'fields': '''int offset = int(column);
    int width = 8 + int(column & 1u);
    color = uvec4(bitfieldExtract(source, offset, width),
                  uint(bitfieldExtract(int(source), offset, width)),
                  bitfieldInsert(source, 0xbbu, offset, width), column);''',
        'find-lsb': 'color = uvec4(uint(findLSB(source)), source, column, 0u);',
        'find-signed-msb': 'color = uvec4(uint(findMSB(int(source))), source, column, 0u);',
        'find-unsigned-msb': 'color = uvec4(uint(findMSB(source)), source, column, 0u);',
        'reverse-count': 'color = uvec4(bitfieldReverse(source), uint(bitCount(source)), source, column);',
    }
    write_integer_graphics_sources(out, 'integer-bitfields', {
        case: 'uint source = 0xf1234560u | column;\n    ' + bodies[case]
        for case in GRAPHICS_BITFIELD_CASES
    })


def write_normalized_packing_graphics_sources(out):
    from compute_owner_cases import NORMALIZED_PACKING_FORMATS

    bodies = {}
    for case, (bits, signed) in NORMALIZED_PACKING_FORMATS.items():
        count = 32 // bits
        suffix = f'{"S" if signed else "U"}norm{count}x{bits}'
        swizzle = '.xy' if count == 2 else ''
        if bits == 16:
            fields = '0x7fff8000u | column'
        else:
            high = '0x7f80ff00' if signed else '0x8080ff00'
            fields = f'{high}u | (1u << column)'
        bodies[case] = f"""vec4 values = vec4(float(column) * 0.5 - 0.5, 0.5, 1.5, -1.5);
    uint packedValue = pack{suffix}(values{swizzle});
    vec{count} unpacked = unpack{suffix}({fields});
    color = uvec4(packedValue, floatBitsToUint(unpacked.x), floatBitsToUint(unpacked.y),
                  {'column' if count == 2 else 'floatBitsToUint(unpacked.w)'});"""
    write_integer_graphics_sources(out, 'normalized-packing', bodies)


def write_integer_graphics_sources(out, name, bodies):
    header = '#version 310 es\nprecision highp float;\nprecision highp int;\n'
    for case, body in bodies.items():
        fragment = out / 'fragment' / case
        fragment.mkdir(parents=True)
        (fragment / f'{name}.vert').write_text(header + '''layout(location=0) in vec4 position;
void main() { gl_Position = position; }
''')
        (fragment / f'{name}.frag').write_text(header + f'''layout(location=0) out uvec4 color;
void main()
{{
    uint column = uint(gl_FragCoord.x);
    {body}
}}
''')
        vertex = out / 'vertex' / case
        vertex.mkdir(parents=True)
        (vertex / f'{name}.vert').write_text(header + f'''layout(location=0) in vec4 position;
flat out uvec4 color;
void main()
{{
    gl_Position = position;
    uint column = uint(abs(position.x) * 2.0);
    {body}
}}
''')
        (vertex / f'{name}.frag').write_text(header + '''flat in uvec4 color;
layout(location=0) out uvec4 result;
void main() { result = color; }
''')


def write_sources(out):
    def prefix(local=(8, 4, 4)):
        return ("#version 310 es\nprecision highp int;\n"
                "layout(local_size_x=%d,local_size_y=%d,local_size_z=%d) in;\n" % local)

    buffers = "".join("layout(std430,binding=%d) buffer Output%d {uint v[];} o%d;\n" %
                      (i, i, i) for i in range(4))
    simple = {
        "store-if": "if((id&1u)!=0u)o0.v[id]=id*3u;else o0.v[id]=id+7u;",
        "if-only": "if((id&1u)!=0u)o0.v[id]=id*3u;",
        "nested": "if((id&8u)!=0u){if((id&4u)!=0u){if((id&2u)!=0u){if((id&1u)!=0u)o0.v[id]=1u;else o0.v[id]=2u;}else o0.v[id]=3u;}else o0.v[id]=4u;}else o0.v[id]=5u;",
        "early-return": "if(id<64u){o0.v[id]=3u;return;}o0.v[id]=5u;",
        "constant-loop": "uint a=id;for(uint i=0u;i<5u;i++)a=a*3u+i;o0.v[id]=a;",
        "dynamic-loop": "uint a=id;for(uint i=0u;i<(defaults[0].x&7u);i++)a=a*3u+i;o0.v[id]=a;",
        "loop-break": "uint a=id;for(uint i=0u;i<7u;i++){if(i==(id&3u))break;a=a*3u+i;}o0.v[id]=a;",
        "nested-loop": "uint a=id;for(uint i=0u;i<3u;i++){for(uint j=0u;j<(id&3u)+1u;j++)a=a*3u+i+j;}o0.v[id]=a;",
        "storage-loop": "for(uint i=0u;i<3u;i++)o0.v[id+i*128u]=o1.v[id]^i;",
        "continue-loop": "uint a=id;for(uint i=0u;i<6u;i++){if((i&1u)==(id&1u))continue;a=a*3u+i;}o0.v[id]=a;",
        "masked-storage-loop": "for(uint i=0u;i<4u;i++){if((i&1u)==(id&1u))continue;o0.v[id+i*128u]=o1.v[id]^i;}",
        "indexed-uniform-loop": "uint a=id;for(uint i=0u;i<3u;i++){if((i&1u)!=(id&1u))a=a*3u+defaults[(id+i*127u)&255u].w;}o0.v[id]=a;",
        "too-deep": "if((id&16u)!=0u){if((id&8u)!=0u){if((id&4u)!=0u){if((id&2u)!=0u){if((id&1u)!=0u)o0.v[id]=1u;else o0.v[id]=2u;}else o0.v[id]=3u;}else o0.v[id]=4u;}else o0.v[id]=5u;}else o0.v[id]=6u;",
    }
    for name, body in simple.items():
        uniforms = "uniform uvec4 defaults[256];\n" if name in ("dynamic-loop", "indexed-uniform-loop") else ""
        (out / (name + ".comp")).write_text(prefix() + buffers + uniforms +
            "void main(){uint id=gl_LocalInvocationIndex;" + body + "}\n")
    (out / "shared-barrier-mask.comp").write_text(prefix((128, 1, 1)) +
        "layout(std430,binding=0) buffer Output {uint v[];} result;\n"
        "shared uint published[128];\n"
        "void main() {\n"
        "  uint lane = gl_LocalInvocationID.x;\n"
        "  published[lane] = 0xa1000000u + lane;\n"
        "  memoryBarrierShared();\n"
        "  barrier();\n"
        "  uint peer = atomicAdd(published[lane ^ 16u], 3u);\n"
        "  if ((lane & 1u) != 0u) {\n"
        "    result.v[lane] = peer + 1u;\n"
        "  } else {\n"
        "    result.v[128u + lane] = peer ^ 7u;\n"
        "  }\n"
        "  memoryBarrierShared();\n"
        "  barrier();\n"
        "  result.v[512u + lane] = published[lane];\n"
        "}\n")
    # The invalid default-array indices belong exclusively to inactive lanes.
    # Dynamic CONST changes packed v0, independently from the outer warp mask.
    (out / "masked-uniform.comp").write_text(prefix() + buffers +
        "uniform uvec4 defaults[256];\nvoid main(){uint id=gl_LocalInvocationIndex;"
        "if((id&1u)!=0u){uint a=defaults[o0.v[id]].y;"
        "o1.v[id]=(a<0x80000000u)?a+3u:a^7u;}else o1.v[id]=id+11u;"
        "o2.v[id]=(id<31u)?0x12345678u:0x89abcdefu;}\n")
    for name, local in (("full128", (8, 4, 4)), ("full125", (5, 5, 5))):
        text = prefix(local) + buffers + "uniform uvec4 defaults[256];\n"
        text += "".join("layout(std140,binding=%d) uniform Block%d {uvec4 v[1024];} b%d;\n" %
                        (24+i, i, i) for i in range(12))
        text += "void main(){uint a=defaults[0].z^defaults[255].w;"
        text += "".join("a=a*33u^b%d.v[0].x^b%d.v[1023].w;" % (i, i) for i in range(12))
        text += "uint id=gl_WorkGroupID.x*%du+gl_LocalInvocationIndex;" % (local[0]*local[1]*local[2])
        text += "if((id&1u)!=0u){o0.v[id]=a^id;a=a+17u;}else{o0.v[id]=a+id;a=a^0x77u;}"
        text += "".join("o%d.v[id]=a^id^%du;" % (i, i*0x10203) for i in range(1, 4)) + "}\n"
        (out / (name + ".comp")).write_text(text)


if __name__ == "__main__":
    from test_gallium_compute_uniforms import main
    main(control_flow=True)
