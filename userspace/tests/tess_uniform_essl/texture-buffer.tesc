#version 320 es
precision highp float;
precision highp int;
layout(vertices = 2) out;
layout(binding = 95) uniform highp samplerBuffer controlTexture;

void main()
{
    if (gl_InvocationID == 0) {
        gl_TessLevelOuter[0] = 1.0;
        gl_TessLevelOuter[1] = texelFetch(controlTexture, gl_InvocationID).x;
    }
    gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;
}
