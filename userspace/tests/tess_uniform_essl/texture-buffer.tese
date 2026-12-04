#version 320 es
precision highp float;
precision highp int;
layout(isolines, equal_spacing) in;
layout(binding = 95) uniform highp samplerBuffer evaluationTexture;
out float sampleValue;

void main()
{
    float fetched = texelFetch(evaluationTexture, int(gl_TessCoord.x)).x;
    sampleValue = fetched + float(textureSize(evaluationTexture));
    gl_Position = gl_in[0].gl_Position;
}
