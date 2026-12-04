#version 310 es
precision highp float;
layout(location=14) in vec4 centerValue;
layout(location=0) out vec4 color;
void main() {
    color = centerValue;
}
