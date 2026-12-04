#version 320 es
precision highp float;
in float sampleValue;
layout(location = 0) out vec4 color;

void main()
{
    color = vec4(sampleValue, 0.0, 0.0, 1.0);
}
