#version 440

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4 mvp;
    vec4 uvScale;  // xy: luma texture, zw: chroma texture
    vec4 misc;     // x: array layer
} ubuf;

layout(binding = 1) uniform sampler2DArray texY;
layout(binding = 2) uniform sampler2DArray texUV;

// NV12, BT.709 limited range -> full range RGB.
void main()
{
    vec3 coord = vec3(v_uv * ubuf.uvScale.xy, ubuf.misc.x);
    float y = (texture(texY, coord).r - 16.0 / 255.0) * (255.0 / 219.0);
    vec2 c = (texture(texUV, coord).rg - 128.0 / 255.0) * (255.0 / 224.0);
    fragColor = vec4(y + 1.5748 * c.y,
                     y - 0.1873 * c.x - 0.4681 * c.y,
                     y + 1.8556 * c.x,
                     1.0);
}
