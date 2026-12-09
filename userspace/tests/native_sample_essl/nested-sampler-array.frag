#version 320 es
precision highp float;
precision highp int;
layout(binding=23) uniform sampler2D images[4][4];
uniform uint selected;
layout(location=0) out vec4 color;
void main()
{
    color = textureLod(images[selected & 3u][selected >> 2u], vec2(0.25), 0.0);
}
