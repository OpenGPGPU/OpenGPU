#version 320 es
precision highp float;
layout(location=15) in vec4 v;
layout(location=0) out vec4 color;
void main() {
    precise float rounded = v.x * v.y + v.z;
    precise float fused = fma(v.x, v.y, v.z);
    color = vec4(fused, rounded, 0.0, 1.0);
}
