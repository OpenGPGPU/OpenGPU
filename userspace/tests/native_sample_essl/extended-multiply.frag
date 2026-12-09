#version 310 es
precision highp float;
precision highp int;

layout(location=0) out uvec4 color;

void main()
{
    uint x = uint(gl_FragCoord.x);
    uint unsignedHigh, unsignedLow;
    int signedHigh, signedLow;
    umulExtended(0xffffffffu - x, 0x80000004u + x, unsignedHigh, unsignedLow);
    imulExtended(int(0x80000001u + x), (int(x) - 2) * 65536, signedHigh, signedLow);
    color = uvec4(unsignedHigh, unsignedLow, uint(signedHigh), uint(signedLow));
}
