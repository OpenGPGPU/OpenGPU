#version 320 es
precision highp float;

layout(location = 0) out vec4 color;

void main()
{
    color = vec4(float(gl_SampleID) * 0.25, 0.0, 1.0, 1.0);
}
