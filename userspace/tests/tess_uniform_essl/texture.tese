#version 320 es
precision highp float;
precision highp int;
layout(isolines, equal_spacing) in;
layout(binding = 95) uniform highp sampler2D evaluationTexture;
out float sampleValue;

void main()
{
    float sampled = textureLod(evaluationTexture, vec2(gl_TessCoord.x, 0.5), 0.0).x;
    float fetched = texelFetch(evaluationTexture, ivec2(0), 0).x;
    sampleValue = sampled + fetched + float(textureSize(evaluationTexture, 0).x);
    gl_Position = gl_in[0].gl_Position;
}
