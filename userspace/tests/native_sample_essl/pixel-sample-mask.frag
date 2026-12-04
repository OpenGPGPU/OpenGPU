#version 310 es
#extension GL_OES_sample_variables : require
precision highp float;
precision highp int;
layout(location=14) centroid in vec4 centerValue;
layout(location=0) out vec4 color;
void main() {
    color = vec4(centerValue.xyz, float(gl_SampleMaskIn[0]));
}
