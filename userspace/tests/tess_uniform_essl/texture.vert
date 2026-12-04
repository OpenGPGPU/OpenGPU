#version 320 es
precision highp float;

void main()
{
    gl_Position = vec4(float(gl_VertexID), 0.0, 0.0, 1.0);
}
