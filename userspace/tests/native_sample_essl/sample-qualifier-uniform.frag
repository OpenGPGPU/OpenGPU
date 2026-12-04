#version 310 es
#extension GL_OES_shader_multisample_interpolation : require
precision highp float;
layout(location=13) flat in vec4 flatValue;
layout(location=15) sample in vec4 varyingValue;
layout(std140, binding=2) uniform ScaleBlock { vec4 scale; };
uniform vec4 bias;
layout(location=0) out vec4 color;
void main() {
    color = varyingValue * scale + flatValue + bias;
}
