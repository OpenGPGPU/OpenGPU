#version 320 es
precision highp float;
precision highp int;

layout(binding = 3) uniform highp samplerBuffer texelBuffer;
layout(binding = 7) uniform highp samplerCubeArray cubeLayers;
layout(binding = 11) uniform highp sampler2DMSArray sampleLayers;
layout(binding = 15) uniform highp usampler2DArray stencilLayers;
layout(location = 0) out vec4 color;

void main()
{
    color = vec4(texelFetch(texelBuffer, 1).r,
                 textureLod(cubeLayers, vec4(1.0, 0.0, 0.0, 1.0), 0.0).g,
                 texelFetch(sampleLayers, ivec3(1, 1, 1), 3).b,
                 float(textureGatherOffset(stencilLayers, vec3(0.375, 0.375, 1.0), ivec2(-1, 1)).x));
}
