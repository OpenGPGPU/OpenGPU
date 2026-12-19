#version 310 es
precision highp float;
layout(location=0) out vec4 rgb8;
layout(location=1) out vec4 rgb16f;
layout(location=2) out vec4 rgb32f;
layout(location=3) out vec4 rgba32f;

void main()
{
    rgb8 = vec4(1.0, 0.25, 0.75, 1.0);
    rgb16f = rgb32f = rgba32f = vec4(-0.5, 0.25, 1.5, 1.0);
}
