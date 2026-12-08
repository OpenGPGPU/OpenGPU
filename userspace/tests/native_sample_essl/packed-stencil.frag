#version 320 es
precision highp float;
precision highp int;

layout(binding = 3) uniform highp sampler2DArray depth24;
layout(binding = 7) uniform highp usampler2DArray stencil24;
layout(binding = 11) uniform highp sampler2DArray depth32;
layout(binding = 15) uniform highp usampler2DArray stencil32;
layout(location = 0) out vec4 color;

void main()
{
    ivec3 coord = ivec3(1, 1, 1);
    color = vec4(texelFetch(depth24, coord, 0).r, float(texelFetch(stencil24, coord, 0).r),
                 texelFetch(depth32, coord, 0).r, float(texelFetch(stencil32, coord, 0).r));
}
