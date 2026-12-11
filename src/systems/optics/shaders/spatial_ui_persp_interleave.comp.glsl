#version 460
#extension GL_EXT_nonuniform_qualifier : enable

// Baseline Pass 2: Lenticular subpixel interleaving from N discrete views stored
// in a row-local half4 (uvec2) storage buffer: idx(y, viewIdx, x) = (y * N + viewIdx) * W + x.
// For each physical R, G, B subpixel, selects its discrete view bin j_c and performs
// horizontal linear interpolation at the subpixel's physical horizontal center x + (c - 1)/3.

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(set = 1, binding = 0) readonly buffer ViewAtlasBuf { uvec2 pixels[]; } viewBuffers[];
layout(set = 2, binding = 0, rgba16f) uniform writeonly image2D images[];

layout(push_constant) uniform Params {
    uint  viewInBuffer;     // Row-local uvec2 (packed RGBA16F) SSBO descriptor of N discrete views
    uint  outputImage;      // Output StorageImage descriptor
    uint  viewCount;        // Discrete view count N (e.g., 40)
    uint  outputWidth;      // Panel width W
    uint  outputHeight;     // Panel height H
    float lenticularPitch;  // p_e in subpixels
    float slant;            // beta in pixels per row
    float phaseOffset;      // o_e in subpixels
    uint  flags;            // bit2: encodeSrgb
} pc;

vec3 linearToSrgb(vec3 c)
{
    c = clamp(c, 0.0, 1.0);
    return mix(1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055,
               c * 12.92, lessThanEqual(c, vec3(0.0031308)));
}

float unpackChannel(uvec2 packed, int ch)
{
    if (ch == 0) return unpackHalf2x16(packed.x).x;
    if (ch == 1) return unpackHalf2x16(packed.x).y;
    return unpackHalf2x16(packed.y).x;
}

void main()
{
    uvec2 pos = gl_GlobalInvocationID.xy;
    if (pos.x >= pc.outputWidth || pos.y >= pc.outputHeight) {
        return;
    }

    float maxX = float(pc.outputWidth - 1u);
    float base = 3.0 * float(pos.x) + 3.0 * pc.slant * float(pos.y);
    const float subOffsets[3] = float[3](-1.0 / 3.0, 0.0, 1.0 / 3.0);

    float outCh[3];
    for (int c = 0; c < 3; ++c) {
        float q = ((base + float(c)) + pc.phaseOffset) / pc.lenticularPitch;
        float f = q - floor(q);
        uint viewIdx = min(uint(floor(f * float(pc.viewCount))), pc.viewCount - 1u);

        float sc = clamp(float(pos.x) + subOffsets[c], 0.0, maxX);
        uint x0 = uint(floor(sc));
        uint x1 = min(x0 + 1u, pc.outputWidth - 1u);
        float du = sc - float(x0);

        uint rowBase = (pos.y * pc.viewCount + viewIdx) * pc.outputWidth;
        uvec2 p0 = viewBuffers[pc.viewInBuffer].pixels[rowBase + x0];
        uvec2 p1 = viewBuffers[pc.viewInBuffer].pixels[rowBase + x1];
        float v0 = unpackChannel(p0, c);
        float v1 = unpackChannel(p1, c);
        outCh[c] = mix(v0, v1, du);
    }

    vec3 color = vec3(outCh[0], outCh[1], outCh[2]);
    if ((pc.flags & 4u) != 0u) {
        color = linearToSrgb(color);
    }
    imageStore(images[pc.outputImage], ivec2(pos), vec4(color, 1.0));
}
