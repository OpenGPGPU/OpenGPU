#version 310 es

precision highp float;
precision highp int;
layout(location = 0) out uvec4 color;

void main()
{
    uint column = uint(gl_FragCoord.x);
    vec2 value = uintBitsToFloat(uvec2(0x387fdfffu, 0xc77fefffu) + column);
    uint halves = packHalf2x16(value);
    uvec2 unpacked = floatBitsToUint(unpackHalf2x16(halves));
    color = uvec4(halves, unpacked, column);
}
