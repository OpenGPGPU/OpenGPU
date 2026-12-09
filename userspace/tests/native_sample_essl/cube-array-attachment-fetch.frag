#version 320 es
precision highp float;
precision highp int;

layout(binding = 11) uniform highp samplerCubeArray faces;
layout(location = 0) out vec4 color;

void main()
{
    vec3 south = vec3(0.0, -1.0, 0.0);
    vec4 rendered = textureLod(faces, vec4(south, 1.0), 1.0);
    vec4 otherLayer = textureLod(faces, vec4(south, 0.0), 1.0);
    vec4 baseMip = textureLod(faces, vec4(south, 1.0), 0.0);
    color = vec4(rendered.r, otherLayer.g, baseMip.b, float(textureSize(faces, 1).z) * 0.25);
}
