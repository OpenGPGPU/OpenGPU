#version 310 es
#extension GL_OES_sample_variables : require
#extension GL_OES_shader_multisample_interpolation : require
#extension GL_NV_shader_noperspective_interpolation : require
precision highp float;
precision highp int;
layout(location=13) noperspective centroid in vec4 centroidValue;
layout(location=14) noperspective in vec4 centerValue;
layout(location=15) sample in vec4 sampleValue;
layout(location=0) out vec4 sampleInfo;
layout(location=1) out vec4 interpolated;
void main() {
    sampleInfo = vec4(float(gl_SampleMaskIn[0]) * 0.0625, gl_SamplePosition, 1.0);
    float selectedX = interpolateAtSample(centerValue, gl_SampleID & 2).x;
    vec2 offset = vec2(0.0, (gl_SamplePosition.y - 0.5) * 0.5);
    interpolated = vec4(centerValue.x, sampleValue.x + 2.0 * selectedX, centroidValue.x,
                        interpolateAtOffset(centroidValue, offset).y);
}
