#version 310 es
#extension GL_OES_sample_variables : require
precision highp float;
precision highp int;
layout(location=0) out vec4 color0;
layout(location=1) out vec4 color1;
void main() {
    color0 = vec4(gl_SamplePosition.xy, 0.25, 0.5);
    color1 = vec4(gl_SamplePosition.yx, float(gl_SampleID), 0.75);
    gl_FragDepth = 0.5;
    gl_SampleMask[0] = int(uint(gl_SampleMaskIn[0]) & (13u | uint(gl_SamplePosition.y * 3.0)));
}
