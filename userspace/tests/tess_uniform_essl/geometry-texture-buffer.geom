#version 320 es
precision highp float;
precision highp int;
layout(lines) in;
layout(points, max_vertices = 1) out;
layout(binding = 95) uniform highp samplerBuffer geometryTexture;
out float sampleValue;

void main()
{
    float fetched = texelFetch(geometryTexture, gl_PrimitiveIDIn).x;
    sampleValue = fetched + (textureSize(geometryTexture) == 2 ? 0.25 : 0.0);
    gl_Position = gl_in[0].gl_Position;
    EmitVertex();
    EndPrimitive();
}
