#version 460
#extension GL_EXT_nonuniform_qualifier : enable

// Pure 3D Off-Axis Pinhole Perspective Projection ("near-large / far-small")
// Method 2: Per-Subpixel (Per-RGB) exact in-place back-to-front compositing.
// Independently traces each physical R, G, B subpixel along its true horizontal center
// s_c = x + (c - 1)/3 and calibrated continuous viewing direction w_c in [-1, 1],
// aligning foreground color and alpha occlusion per subpixel without intermediate views.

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

    vec3 bgLinear = vec3(pc.matteLinear);
    if (useSceneBg) {
        vec3 bg = imageLoad(images[pc.bgImage], ivec2(pos)).rgb;
        bgLinear = sceneBgIsSrgb ? srgbToLinear(bg) : bg;
    }

    // Physical horizontal subpixel centers: x - 1/3, x, x + 1/3.
    const float subOffsets[3] = float[3](-1.0 / 3.0, 0.0, 1.0 / 3.0);
    float s[3];
    float w[3];
    float outCh[3];
    for (int c = 0; c < 3; ++c) {
        s[c] = float(pos.x) + subOffsets[c];
        w[c] = subpixelDirection(pos.x, pos.y, c);
        outCh[c] = (useSceneBg || useMatteBacking) ? bgLinear[c] : 0.0;
    }

    uint startLayer = 0u;
    if (!useSceneBg && !useMatteBacking && pc.layerCount > 0u) {
        vec4 g0 = buffers[pc.layerGeomBuffer].entries[0u];
        float v0 = pc.principalY + (float(pos.y) - pc.principalY) * g0.x;
        float v0Norm = (clamp(v0, 0.0, maxY) + 0.5) * invH;
        for (int c = 0; c < 3; ++c) {
            float u0 = pc.principalX + (s[c] - pc.principalX) * g0.x + w[c] * g0.y;
            float u0Norm = (clamp(u0, 0.0, maxX) + 0.5) * invW;
            outCh[c] = textureLod(textureArrays[pc.layerTexArray], vec3(u0Norm, v0Norm, 0.0), 0.0)[c];
        }
        startLayer = 1u;
    }

    // Traverse layers back-to-front; note that vertical coordinate v is shared by R, G, B.
    for (uint l = startLayer; l < pc.layerCount; ++l) {
        vec4 g = buffers[pc.layerGeomBuffer].entries[l];
        float v = pc.principalY + (float(pos.y) - pc.principalY) * g.x;
        bool extendEdge = (g.z > 0.5);
        bool vValid = extendEdge || (v >= 0.0 && v <= maxY);
        if (!vValid) {
            continue;
        }
        float vNorm = (clamp(v, 0.0, maxY) + 0.5) * invH;
        float layerF = float(l);

        for (int c = 0; c < 3; ++c) {
            float u = pc.principalX + (s[c] - pc.principalX) * g.x + w[c] * g.y;
            if (!extendEdge && (u < 0.0 || u > maxX)) {
                continue;
            }
            float uNorm = (clamp(u, 0.0, maxX) + 0.5) * invW;
            vec4 fg = textureLod(textureArrays[pc.layerTexArray], vec3(uNorm, vNorm, layerF), 0.0);
            outCh[c] = fg[c] + (1.0 - fg.a) * outCh[c];
        }
    }

    vec3 color = vec3(outCh[0], outCh[1], outCh[2]);
    if (encodeSrgb) {
        color = linearToSrgb(color);
    }
    imageStore(images[pc.outputImage], ivec2(pos), vec4(color, 1.0));
}
