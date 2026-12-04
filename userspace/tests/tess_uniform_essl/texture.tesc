#version 320 es
precision highp float;
layout(vertices = 2) out;
layout(binding = 95) uniform highp sampler2D controlTexture;

void main()
{
    if (gl_InvocationID == 0) {
        gl_TessLevelOuter[0] = 1.0;
        gl_TessLevelOuter[1] = textureLod(controlTexture, vec2(0.5), 0.0).x;
    }
    gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;
}
