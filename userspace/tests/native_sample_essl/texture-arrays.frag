#version 310 es
precision highp float;
layout(binding = 2) uniform highp sampler2DArray colorImage;
layout(binding = 9) uniform highp sampler2DArrayShadow depthImage;
layout(location = 14) in vec4 centerValue;
layout(location = 0) out vec4 color;
void main() {
    vec2 uv = centerValue.xy * 0.25 + 0.5;
    color = textureLod(colorImage, vec3(uv, 1.0), 1.0) +
            vec4(texture(depthImage, vec4(uv, 0.0, 0.5)));
}
