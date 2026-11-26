#version 460
#extension GL_EXT_nonuniform_qualifier : require

layout(local_size_x = 32) in;
layout(set = 2, binding = 0, rgba16f) uniform image2D images[];
layout(push_constant) uniform PushConsts {
    uint overlay;
    uint background;
    uvec2 extent;
    uint method;
    float pitch;
    float slant;
    float phaseOffset;
    float shift;
    vec4 subpixels;
} pushConsts;

const uint interlaced40 = 1u;
const uint sharedGreen = 2u;
const int viewCount = 40;
const int groupWidth = 32;
const int tileWidth = groupWidth + 2;
// Store all 40 RGBA16F views of this row segment. The two halo columns
// support subpixel interpolation across workgroup boundaries.
shared uvec2 viewTiles[viewCount * tileWidth];

vec4 overlayAt(float x, int y) {
    float u = clamp(x, 0.0, float(pushConsts.extent.x - 1u));
    int lo = int(floor(u));
    int hi = min(lo + 1, int(pushConsts.extent.x) - 1);
    return mix(imageLoad(images[pushConsts.overlay], ivec2(lo, y)),
               imageLoad(images[pushConsts.overlay], ivec2(hi, y)), fract(u));
}

float phaseAt(ivec2 pixel, int channel) {
    float phase = (float(pixel.x) + pushConsts.subpixels[channel] - pushConsts.slant * float(pixel.y))
                / max(abs(pushConsts.pitch), 1.0e-5) + pushConsts.phaseOffset;
    return fract(phase);
}

float displacement(float phase) {
    const float halfCone = radians(12.5);
    return pushConsts.shift * (tan((2.0 * phase - 1.0) * halfCone) / tan(halfCone));
}

uvec2 storeHalf(vec4 color) {
    return uvec2(packHalf2x16(color.rg), packHalf2x16(color.ba));
}

vec4 loadHalf(uvec2 value) {
    return vec4(unpackHalf2x16(value.x), unpackHalf2x16(value.y));
}

vec4 fromView(int view, float column) {
    int lo = int(floor(column));
    int base = view * tileWidth;
    return mix(loadHalf(viewTiles[base + lo]),
               loadHalf(viewTiles[base + min(lo + 1, tileWidth - 1)]), fract(column));
}

void main() {
    ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
    int lane = int(gl_LocalInvocationIndex);
    int groupX = int(gl_WorkGroupID.x) * groupWidth;
    if (pushConsts.method == interlaced40) {
        for (int view = 0; view < viewCount; ++view) {
            float dx = displacement((float(view) + 0.5) / float(viewCount));
            for (int col = lane; col < tileWidth; col += groupWidth) {
                viewTiles[view * tileWidth + col] = storeHalf(
                    overlayAt(float(groupX + col - 1) + dx, pixel.y));
            }
        }
        // The final partial workgroup also participates before its extra lanes exit.
        barrier();
    }
    if (pixel.x >= int(pushConsts.extent.x)) return;

    vec3 base = imageLoad(images[pushConsts.background], pixel).rgb;
    vec3 result;
    if (pushConsts.method == sharedGreen) {
        vec4 fg = overlayAt(float(pixel.x) + displacement(phaseAt(pixel, 1)), pixel.y);
        result = fg.rgb + (1.0 - fg.a) * base;
    } else {
        for (int c = 0; c < 3; ++c) {
            float phase = phaseAt(pixel, c);
            // Convert the physical position within this pixel to a texture
            // offset relative to its center. Supports RGB and BGR layouts.
            float sub = clamp(pushConsts.subpixels[c] - 1.0 / 3.0, -1.0, 1.0);
            vec4 fg;
            if (pushConsts.method == interlaced40) {
                int view = min(int(phase * float(viewCount)), viewCount - 1);
                fg = fromView(view, float(lane + 1) + sub);
            } else {
                fg = overlayAt(float(pixel.x) + sub + displacement(phase), pixel.y);
            }
            // Each physical subpixel has its own coverage at a silhouette.
            result[c] = fg[c] + (1.0 - fg.a) * base[c];
        }
    }
    imageStore(images[pushConsts.background], pixel, vec4(result, 1.0));
}
