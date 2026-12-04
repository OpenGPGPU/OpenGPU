#version 310 es
#extension GL_OES_sample_variables : require
#extension GL_OES_shader_multisample_interpolation : require
precision highp float;
layout(location=0) in vec4 position;
layout(location=14) out vec4 centerValue;
layout(location=15) sample out vec4 varyingValue;
void main() {
    gl_Position = position;
    centerValue = position.yzwx;
    varyingValue = position;
}
