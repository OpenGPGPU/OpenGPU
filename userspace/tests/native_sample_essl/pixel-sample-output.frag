#version 310 es
#extension GL_OES_sample_variables : require
precision highp float;
precision highp int;
layout(location=0) out vec4 color0;
layout(location=1) out vec4 color1;
void main() {
    color0 = vec4(0.25, 0.25, 0.25, 0.75);
    color1 = vec4(0.25, 0.25, float(gl_SampleMaskIn[0]), 0.75);
    gl_FragDepth = 0.5;
    gl_SampleMask[0] = int(uint(gl_SampleMaskIn[0]) & 14u);
}
