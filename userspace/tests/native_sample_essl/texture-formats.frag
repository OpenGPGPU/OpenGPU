#version 310 es
precision highp float;
layout(binding = 2) uniform highp sampler2D packedImage;
layout(binding = 9) uniform highp sampler3D volumeImage;
layout(binding = 11) uniform highp samplerCubeShadow depthImage;
layout(location = 14) in vec4 centerValue;
layout(location = 0) out vec4 color;

void main()
{
    vec2 uv = centerValue.xy * 0.25 + 0.5;
    vec4 packedColor = textureLod(packedImage, uv, 1.0);
    vec4 volumeColor = textureGrad(volumeImage, vec3(uv, 0.75),
                                   vec3(0.75, 0.0, 0.5), vec3(0.0, 0.5, 0.0));
    vec4 direction = vec4(uv, 1.0, 0.5);
    float compared = texture(depthImage, direction) + texture(depthImage, direction, 0.75);
    color = packedColor + volumeColor + vec4(compared);
}
