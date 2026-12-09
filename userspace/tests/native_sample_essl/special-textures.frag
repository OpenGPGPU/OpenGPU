#version 320 es
precision highp float;
precision highp int;

layout(binding = 3) uniform highp samplerBuffer texelBuffer;
layout(binding = 7) uniform highp samplerCubeArray cubeLayers;
layout(binding = 11) uniform highp usampler2DMSArray sampleLayers;
layout(binding = 15) uniform highp usampler2DArray stencilLayers[2][2];
uniform uint selected;
layout(location = 0) flat in float lastTexel;
layout(location = 0) out vec4 color;

void main()
{
    int column = int(gl_FragCoord.x);
    int index = (column & 1) * (textureSize(texelBuffer) - 1);
    float cube = float(textureSize(cubeLayers, 0).z - 1);
    int layer = textureSize(sampleLayers).z - 1;
    uvec4 stencil = textureGatherOffset(stencilLayers[selected & 1u][selected >> 1u],
                                      vec3(0.375, 0.375, 1.0), ivec2(column - 2, 1));
    color = vec4(texelFetch(texelBuffer, index).r + 0.125 * lastTexel,
                 textureLod(cubeLayers, vec4(0.0, 0.0, -1.0, cube), 0.0).g,
                 float(texelFetch(sampleLayers, ivec3(1, 1, layer), column).b),
                 float(stencil.x));
}
