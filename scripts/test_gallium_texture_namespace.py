#!/usr/bin/env python3
"""Actual Mesa global texture units mapped to retained native compute views."""


def selections():
    return {
        "low16": list(range(16)),
        "middle16": list(range(16, 32)),
        "high16": list(range(32, 48)),
        "mixed16": [(17 * i) % 48 for i in range(16)],
        "full32": list(range(16, 48)),
        "rgba": [47],
    }


def write_sources(out, checked_arrays=False):
    if checked_arrays:
        declarations = """#version 320 es
precision highp int;
layout(local_size_x=4) in;
layout(binding=8) uniform highp usamplerBuffer bank[16];
layout(binding=43) uniform highp usamplerBuffer other;
layout(std430,binding=0) readonly buffer Params { uint index; } p;
layout(std430,binding=1) writeonly buffer Results { uint value[]; } r;
"""
        (out / "checked-arrays.comp").write_text(declarations + """\
void main() {
    r.value[gl_GlobalInvocationID.x] = texelFetch(bank[p.index], 0).x +
        uint(textureSize(bank[p.index])) + texelFetch(other, 0).x;
}
""")
        (out / "buffer-texture-range.comp").write_text("""#version 320 es
precision highp int;
precision highp float;
layout(local_size_x=4) in;
layout(binding=8) uniform highp samplerBuffer floats;
layout(binding=9) uniform highp isamplerBuffer integers;
layout(binding=43) uniform highp usamplerBuffer unsigneds[2];
layout(std430,binding=0) readonly buffer Params { uint bank; int indices[4]; } params;
layout(std430,binding=1) writeonly buffer Results { uvec4 values[]; } result;

void main() {
    uint lane = gl_LocalInvocationID.x;
    int index = params.indices[lane];
    uint base = lane * 4u;
    result.values[base] = floatBitsToUint(texelFetch(floats, index));
    result.values[base + 1u] = uvec4(texelFetch(integers, index));
    result.values[base + 2u] = texelFetch(unsigneds[params.bank], index);
    result.values[base + 3u] = uvec4(textureSize(floats), textureSize(integers),
                                     textureSize(unsigneds[params.bank]), 0);
}
""")
        gather = """#version 320 es
precision highp float;
precision highp int;
layout(local_size_x=4) in;
layout(binding=8) uniform highp usampler2D bank[2];
layout(binding=43) uniform highp usamplerBuffer other;
layout(std430,binding=0) readonly buffer Params { uint index; int x; int y; } p;
layout(std430,binding=1) writeonly buffer Results { uint value[]; } r;
"""
        (out / "checked-gather.comp").write_text(gather + """void main() {
    uint gathered = textureGatherOffset(bank[p.index], vec2(0.5), ivec2(p.x, p.y), 1).x;
    r.value[gl_GlobalInvocationID.x] = gathered + texelFetch(other, 0).x;
}
""")
        (out / "checked-gather-cube-array.comp").write_text(gather + """\
layout(binding=44) uniform highp samplerCubeArray cubes;
void main() {
    uint lane = gl_LocalInvocationID.x;
    uint gathered = textureGatherOffset(bank[p.index], vec2(0.5), ivec2(p.x, p.y), 1).x;
    r.value[lane] = gathered + texelFetch(other, 0).x;
    r.value[4u + lane] = floatBitsToUint(texture(cubes, vec4(1., 0., 0., 0.)).r);
    r.value[8u + lane] = floatBitsToUint(textureLod(cubes, vec4(-1., 0., 0., 1.), 1.).g);
}
""")
        (out / "checked-gather-stencil-array.comp").write_text(gather + """\
layout(binding=44) uniform highp sampler2DArray depthView;
layout(binding=45) uniform highp usampler2DArray stencilView;
void main() {
    uint lane = gl_LocalInvocationID.x;
    uint gathered = textureGatherOffset(bank[p.index], vec2(0.5), ivec2(p.x, p.y), 1).x;
    r.value[lane] = gathered + texelFetch(other, 0).x;
    vec3 point = vec3(0.75, 0.25, uintBitsToFloat((lane >> 1u) * 0x3f800000u));
    r.value[4u + lane] = floatBitsToUint(textureLod(depthView, point, 0.).r);
    r.value[8u + lane] = textureLod(stencilView, point, 0.).r;
}
""")
        for interleaved in (False, True):
            name = "checked-gather-msaa-interleaved" if interleaved else "checked-gather-msaa"
            type_prefix = "u" if interleaved else ""
            red = "sampleValue.r" if interleaved else "floatBitsToUint(sampleValue.r)"
            green = "sampleValue.g" if interleaved else "floatBitsToUint(sampleValue.g)"
            (out / f"{name}.comp").write_text(gather + f"""\
layout(binding=44) uniform highp sampler2DMSArray planes;
layout(binding=45) uniform highp {type_prefix}sampler2DMS samples;
void main() {{
    uint lane = gl_LocalInvocationID.x;
    uint gathered = textureGatherOffset(bank[p.index], vec2(0.5), ivec2(p.x, p.y), 1).x;
    r.value[lane] = gathered + texelFetch(other, 0).x;
    vec2 arrayValue = texelFetch(planes, ivec3(1, 0, int(lane >> 1u)), int(lane & 1u)).rg;
    {type_prefix}vec2 sampleValue = texelFetch(samples, ivec2(0, 1), int(lane)).rg;
    r.value[4u + lane] = floatBitsToUint(arrayValue.r);
    r.value[8u + lane] = floatBitsToUint(arrayValue.g);
    r.value[12u + lane] = {red};
    r.value[16u + lane] = {green};
    r.value[20u + lane] = uint(textureSize(planes).z);
    r.value[24u + lane] = uint(textureSize(samples).x);
}}
""")
        for mode in ("image", "mixed", "counter"):
            bindings = "layout(r32ui,binding=2) writeonly uniform highp uimageBuffer sink;\n"
            if mode != "image":
                bindings += "layout(std140,binding=9) uniform Params2 { uint delta; } u;\n"
            count_visit = ""
            if mode == "counter":
                bindings += "layout(binding=0,offset=0) uniform atomic_uint visits;\n"
                count_visit = "    atomicCounterIncrement(visits);\n"
            index = "p.index" if mode == "image" else "p.index + u.delta"
            (out / f"checked-arrays-{mode}.comp").write_text(declarations + bindings + f"""\
void main() {{
    uint index = {index};
    uint id = gl_GlobalInvocationID.x;
    uint value = texelFetch(bank[index], 0).x + uint(textureSize(bank[index])) +
        texelFetch(other, 0).x;
    r.value[id] = value;
    imageStore(sink, int(id), uvec4(value));
{count_visit}}}
""")
        return
    for name, units in selections().items():
        text = ("#version 310 es\n#extension GL_EXT_texture_buffer : require\n"
                "precision highp int;\nlayout(local_size_x=4) in;\n")
        text += "".join("layout(binding=%d) uniform highp usamplerBuffer src%d;\n" % (unit, i)
                        for i, unit in enumerate(units))
        text += "".join("layout(std430,binding=%d) buffer Output%d {uint v[];} out%d;\n" % (i, i, i)
                        for i in range(4))
        text += "void main(){uint id=gl_GlobalInvocationID.x;uint value=0x713a2b09u;\n"
        if name == "rgba":
            text = text[:text.index("void main()")]
            text += "void main(){uint id=gl_GlobalInvocationID.x;uvec4 value=texelFetch(src0,int(id));\n"
            text += "".join("out%d.v[id]=value.%s;\n" % (i, "xyzw"[i]) for i in range(4)) + "}\n"
            (out / (name + ".comp")).write_text(text)
            continue
        if name == "full32":
            text += "".join("value=value ^ (uint(textureSize(src%d)) << %du);\n" % (i, 1+i%7 if i%3==0 else 0)
                            for i in range(len(units)))
            text += "value=value*33u ^ texelFetch(src31,int(id)).x;\n"
        else:
            text += "".join("value=value*33u ^ texelFetch(src%d,int(id)).x;\n" % i for i in range(len(units)))
        text += "".join("out%d.v[id]=value ^ %du;\n" % (i, i * 0x10203) for i in range(4)) + "}\n"
        (out / (name + ".comp")).write_text(text)
    high = (out / "high16.comp").read_text()
    (out / "invalid48.comp").write_text(high.replace("binding=47", "binding=48"))
    full = (out / "full32.comp").read_text()
    (out / "too-many.comp").write_text(full.replace("void main()",
        "layout(binding=0) uniform highp usamplerBuffer extra;\nvoid main()").replace(
            "uint value=", "uint value=texelFetch(extra,int(id)).x ^ "))


if __name__ == "__main__":
    from test_gallium_compute_uniforms import main
    main(buffer_resources=True, texture_namespaces=True)
