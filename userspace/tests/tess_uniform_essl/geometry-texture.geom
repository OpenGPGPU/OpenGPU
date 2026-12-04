#version 320 es
precision highp float;
precision highp int;
layout(lines) in;
layout(points, max_vertices = 1) out;
layout(binding = 95) uniform highp sampler2D geometryTexture;
out float sampleValue;

void main()
{
    float sampled = textureLod(geometryTexture, vec2(0.5), 0.0).x;
    float fetched = texelFetch(geometryTexture, ivec2(0), 0).x;
    sampleValue = sampled + fetched + (textureSize(geometryTexture, 0).x == 1 ? 0.25 : 0.0);
    gl_Position = gl_in[0].gl_Position;
    EmitVertex();
    EndPrimitive();
}
