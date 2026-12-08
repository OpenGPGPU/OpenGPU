#version 320 es
precision highp float;
precision highp int;

layout(binding = 11) uniform highp sampler2DMSArray attachment;
layout(binding = 12) uniform highp sampler2DMS planes;
uniform int finalSample;
layout(location = 0) out vec4 color;

void main()
{
    vec4 first = texelFetch(attachment, ivec3(0, 0, 1), 0);
    vec4 last = texelFetch(attachment, ivec3(3, 3, 1), finalSample);
    float planeBlue = texelFetch(planes, ivec2(1, 1), 1).b;
    color = vec4(first.r, last.r, planeBlue, last.a);
}
