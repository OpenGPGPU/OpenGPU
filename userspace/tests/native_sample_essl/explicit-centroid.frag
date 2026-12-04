#version 310 es
#extension GL_OES_shader_multisample_interpolation : require
precision highp float;
layout(location=14) in vec4 centerValue;
layout(location=0) out vec4 color;
void main() {
    color = vec4(interpolateAtCentroid(centerValue).xy, centerValue.zw);
}
