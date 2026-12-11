#version 460
#extension GL_EXT_nonuniform_qualifier : enable

// Pure 3D Off-Axis Pinhole Perspective Projection ("near-large / far-small")
// Method 1: Single-Subpixel (Shared-Green) in-place back-to-front compositing.
// Structurally aligned with Per-Subpixel (identical vertical/horizontal early-out)
// so timing differences strictly isolate 1 shared green ray vs. 3 independent R/G/B rays.

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform sampler2DArray textureArrays[];
layout(set = 1, binding = 0) readonly buffer LayerGeomBuf { vec4 entries[]; } buffers[];
layout(set = 2, binding = 0, rgba16f) uniform image2D images[];

layout(push_constant) uniform Params {
    uint  layerTexArray;    // sampler2DArray descriptor for back-to-front premultiplied linear RGBA UI layers
    uint  layerGeomBuffer;  // SSBO descriptor: entries[l] = vec4(Z/D, (1 - Z/D) * f * tan(Theta), extendEdge, 0)
    uint  bgImage;          // Optional scene background StorageImage descriptor (used when bit 0 of flags is set)
    uint  outputImage;      // Output StorageImage descriptor
    uint  layerCount;       // Number of UI layers
    uint  outputWidth;      // Panel width W
    uint  outputHeight;     // Panel height H
    float principalX;       // c_x = (W - 1) * 0.5
    float principalY;       // c_y = (H - 1) * 0.5
    float lenticularPitch;  // p_e in subpixels
    float slant;            // beta in pixels per row
    float phaseOffset;      // o_e in subpixels
    float halfAngleRad;     // Viewing-zone half-angle Theta in radians
    float invTanHalfAngle;  // 1.0 / tan(Theta)
    float orientation;      // rho in {-1.0, +1.0}
    float matteLinear;      // Solid linear backing color (used when bit 1 of flags is set)
    uint  flags;            // bit0: useSceneBg, bit1: useMatteBacking, bit2: encodeSrgb, bit3: sceneBgIsSrgb
} pc;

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

float subpixelDirection(uint x, uint y, int ch)
{
    float base = 3.0 * float(x) + 3.0 * pc.slant * float(y);
    float q = ((base + float(ch)) + pc.phaseOffset) / pc.lenticularPitch;
    float f = q - floor(q);
    float theta = pc.orientation * (2.0 * f - 1.0) * pc.halfAngleRad;
    return tan(theta) * pc.invTanHalfAngle;
}

void main()
{
    uvec2 pos = gl_GlobalInvocationID.xy;
    if (pos.x >= pc.outputWidth || pos.y >= pc.outputHeight) {
        return;
    }

    float maxX = float(pc.outputWidth - 1u);
    float maxY = float(pc.outputHeight - 1u);
    float invW = 1.0 / float(pc.outputWidth);
    float invH = 1.0 / float(pc.outputHeight);

    bool useSceneBg      = (pc.flags & 1u) != 0u;
    bool useMatteBacking = (pc.flags & 2u) != 0u;
    bool encodeSrgb      = (pc.flags & 4u) != 0u;
    bool sceneBgIsSrgb   = (pc.flags & 8u) != 0u;

    // Single representative ray along the green subpixel at pixel center (s = x, w = w_G).
    float sG = float(pos.x);
    float wG = subpixelDirection(pos.x, pos.y, 1);

    vec3 color = vec3(0.0);
    uint startLayer = 0u;

    if (useSceneBg) {
        vec3 bg = imageLoad(images[pc.bgImage], ivec2(pos)).rgb;
        color = sceneBgIsSrgb ? srgbToLinear(bg) : bg;
    } else if (useMatteBacking) {
        color = vec3(pc.matteLinear);
    } else if (pc.layerCount > 0u) {
        // Start from the farthest opaque background layer (layer 0, clamp-to-edge).
        vec4 g0 = buffers[pc.layerGeomBuffer].entries[0u];
        float v0 = pc.principalY + (float(pos.y) - pc.principalY) * g0.x;
        float u0 = pc.principalX + (sG - pc.principalX) * g0.x + wG * g0.y;
        vec2 uv0 = vec2((clamp(u0, 0.0, maxX) + 0.5) * invW, (clamp(v0, 0.0, maxY) + 0.5) * invH);
        color = textureLod(textureArrays[pc.layerTexArray], vec3(uv0, 0.0), 0.0).rgb;
        startLayer = 1u;
    }

    // Identical back-to-front loop and vertical/horizontal early-out as Per-Subpixel.
    for (uint l = startLayer; l < pc.layerCount; ++l) {
        vec4 g = buffers[pc.layerGeomBuffer].entries[l];
        float v = pc.principalY + (float(pos.y) - pc.principalY) * g.x;
        bool extendEdge = (g.z > 0.5);
        if (!extendEdge && (v < 0.0 || v > maxY)) {
            continue;
        }
        float u = pc.principalX + (sG - pc.principalX) * g.x + wG * g.y;
        if (!extendEdge && (u < 0.0 || u > maxX)) {
            continue;
        }
        vec2 uv = vec2((clamp(u, 0.0, maxX) + 0.5) * invW, (clamp(v, 0.0, maxY) + 0.5) * invH);
        vec4 fg = textureLod(textureArrays[pc.layerTexArray], vec3(uv, float(l)), 0.0);
        color = fg.rgb + (1.0 - fg.a) * color;
    }

    if (encodeSrgb) {
        color = linearToSrgb(color);
    }
    imageStore(images[pc.outputImage], ivec2(pos), vec4(color, 1.0));
}
