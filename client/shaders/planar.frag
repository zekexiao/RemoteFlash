#version 440

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4 mvp;
    vec4 uvScale;  // xy: luma texture, zw: chroma textures
    vec4 misc;
} ubuf;

layout(binding = 1) uniform sampler2D texY;
layout(binding = 2) uniform sampler2D texU;
layout(binding = 3) uniform sampler2D texV;

// Planar YUV (4:2:0 or 4:4:4), BT.709 limited range -> full range RGB. The
// chroma planes are sampled with their own scale, so 4:2:0 works without a
// separate shader even though the planes are half sized.
void main()
{
    float y = (texture(texY, v_uv * ubuf.uvScale.xy).r - 16.0 / 255.0) * (255.0 / 219.0);
    float u = (texture(texU, v_uv * ubuf.uvScale.zw).r - 128.0 / 255.0) * (255.0 / 224.0);
    float v = (texture(texV, v_uv * ubuf.uvScale.zw).r - 128.0 / 255.0) * (255.0 / 224.0);
    fragColor = vec4(y + 1.5748 * v,
                     y - 0.1873 * u - 0.4681 * v,
                     y + 1.8556 * u,
                     1.0);
}
