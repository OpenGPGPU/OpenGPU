#version 310 es
#extension GL_OES_shader_multisample_interpolation : require
precision highp float;
precision highp int;
layout(location=14) in vec4 centerValue;
uniform int chosenSample;
uniform vec2 pixelOffset;
layout(location=0) out vec4 color;
void main() {
    vec4 atCentroid = interpolateAtCentroid(centerValue);
    vec4 atSample = interpolateAtSample(centerValue, chosenSample);
    vec4 atOffset = interpolateAtOffset(centerValue, pixelOffset);
    color = vec4(centerValue.x, atCentroid.y, atSample.z, atOffset.w);
}
