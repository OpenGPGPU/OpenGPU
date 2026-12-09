#version 320 es
precision highp float;
precision highp int;

layout(location = 0) in vec4 position;
layout(binding = 3) uniform highp samplerBuffer texelBuffer;
layout(location = 0) flat out float lastTexel;

void main()
{
    gl_Position = position;
    lastTexel = texelFetch(texelBuffer, textureSize(texelBuffer) - 1).g;
}
