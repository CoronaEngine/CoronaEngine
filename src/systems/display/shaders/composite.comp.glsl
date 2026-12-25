#version 460
#extension GL_EXT_nonuniform_qualifier : enable

struct Layer {
    uint image;
    uint flags;
    uint width;
    uint height;
    uint x;
    uint y;
    uint extentWidth;
    uint extentHeight;
};

layout(push_constant) uniform PushConsts {
    Layer lower;
    Layer upper;
    uint outputImage;
    uint outputWidth;
    uint outputHeight;
    uint encodeOutputSrgb;
} pushConsts;

layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(set = 2, binding = 0, rgba16f) uniform image2D images[];

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

vec3 srgbToLinear(vec3 c)
{
    c = clamp(c, 0.0, 1.0);
    return mix(pow((c + 0.055) / 1.055, vec3(2.4)),
               c / 12.92, lessThanEqual(c, vec3(0.04045)));
}

vec3 linearToSrgb(vec3 c)
{
    c = clamp(c, 0.0, 1.0);
    return mix(1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055,
               c * 12.92, lessThanEqual(c, vec3(0.0031308)));
}

// ImageDescription::sample_flags. Decode each sample before filtering,
// including premultiplied data whose alpha was applied in the encoded domain.
vec4 readPixel(Layer layer, ivec2 pos)
{
    vec4 s = texelFetch(textures[layer.image], pos, 0);
    if ((layer.flags & 1u) != 0u) s = s.bgra;
    float alpha = (layer.flags & 6u) == 0u ? 1.0 : clamp(s.a, 0.0, 1.0);
    if (alpha == 0.0) return vec4(0.0);
    if ((layer.flags & 2u) != 0u) s.rgb /= alpha;
    if ((layer.flags & 8u) == 0u) s.rgb = srgbToLinear(s.rgb);
    return vec4(s.rgb * alpha, alpha);
}

vec4 sampleLayer(Layer layer, uvec2 pixel)
{
    uvec2 extent = uvec2(layer.extentWidth, layer.extentHeight);
    uvec2 local = pixel - uvec2(layer.x, layer.y);
    if (any(greaterThanEqual(local, extent))) return vec4(0.0);
    ivec2 size = ivec2(layer.width, layer.height);
    if (size == ivec2(extent)) return readPixel(layer, ivec2(local));
    vec2 uv = (vec2(local) + 0.5) / vec2(extent);
    vec2 texel = uv * vec2(size) - 0.5;
    ivec2 base = ivec2(floor(texel));
    ivec2 lo = clamp(base, ivec2(0), size - 1);
    ivec2 hi = clamp(base + 1, ivec2(0), size - 1);
    vec2 f = fract(texel);
    return mix(mix(readPixel(layer, lo), readPixel(layer, ivec2(hi.x, lo.y)), f.x),
               mix(readPixel(layer, ivec2(lo.x, hi.y)), readPixel(layer, hi), f.x), f.y);
}

void main()
{
    uvec2 pos = gl_GlobalInvocationID.xy;
    if (pos.x >= pushConsts.outputWidth || pos.y >= pushConsts.outputHeight) return;
    vec4 lower = sampleLayer(pushConsts.lower, pos);
    vec4 upper = sampleLayer(pushConsts.upper, pos);
    vec3 color = upper.rgb + lower.rgb * (1.0 - upper.a);
    // Only UNORM presentation needs encoding here. SRGB encodes in the blit.
    if (pushConsts.encodeOutputSrgb != 0u) color = linearToSrgb(color);
    imageStore(images[pushConsts.outputImage], ivec2(pos), vec4(color, 1.0));
}
