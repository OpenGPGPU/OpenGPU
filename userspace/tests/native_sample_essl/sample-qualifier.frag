#version 310 es
#extension GL_OES_sample_variables : require
#extension GL_OES_shader_multisample_interpolation : require
precision highp float;
precision highp int;
layout(location=15) sample in vec4 varyingValue;
layout(location=0) out vec4 color;
void main() {
    color = vec4(varyingValue.xyz, float(gl_SampleMaskIn[0]));
}
