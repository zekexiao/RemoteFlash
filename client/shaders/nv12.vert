#version 440

layout(location = 0) in vec2 position;
layout(location = 1) in vec2 texcoord;
layout(location = 0) out vec2 v_uv;

layout(std140, binding = 0) uniform buf {
    mat4 mvp;
    vec2 uvScale;
    float layer;
} ubuf;

void main()
{
    v_uv = texcoord * ubuf.uvScale;
    gl_Position = ubuf.mvp * vec4(position, 0.0, 1.0);
}
