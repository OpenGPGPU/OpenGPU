#version 310 es
#extension GL_OES_sample_variables : require
#extension GL_OES_shader_multisample_interpolation : require
precision highp float;
precision highp int;
layout(location=15) in vec4 position;
layout(location=0) out vec4 color;
void main() {
    float center = interpolateAtOffset(position, vec2(0.0)).x;
    float atCentroid = interpolateAtCentroid(position).x;
    float sampleValue = interpolateAtSample(position, gl_SampleID).x;
    vec2 offset = vec2(0.25, gl_SamplePosition.y * 0.25);
    float offsetValue = interpolateAtOffset(position, offset).y;
    color = vec4(center, atCentroid, sampleValue, offsetValue);
}
