#version 460
#extension GL_EXT_nonuniform_qualifier : enable

// Pure 3D Off-Axis Pinhole Perspective Projection ("near-large / far-small")
// Baseline Pass 1: Synthesize N discrete off-axis perspective views into a
// row-local half4 (RGBA16F) storage buffer indexed as (y * N + viewIdx) * W + x.
// Keeping all N views of scanline y within 384 KB gives optimal L2/TLB locality
// during interleaving for a strictly fair, optimized multiview baseline.
// Dispatch: (groups8(W), groups8(H), N).

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform sampler2DArray textureArrays[];
layout(set = 1, binding = 0) readonly  buffer LayerGeomBuf { vec4  entries[]; } geomBuffers[];
layout(set = 1, binding = 0) writeonly buffer ViewAtlasBuf { uvec2 pixels[];  } viewBuffers[];

layout(push_constant) uniform Params {
    uint  layerTexArray;    // sampler2DArray descriptor for premultiplied linear RGBA UI layers
    uint  layerGeomBuffer;  // SSBO descriptor: entries[l] = vec4(Z/D, (1 - Z/D) * f * tan(Theta), extendEdge, 0)
    uint  viewOutBuffer;    // Output row-local uvec2 (packed RGBA16F) SSBO descriptor
    uint  layerCount;       // Number of UI layers
    uint  viewCount;        // Discrete view count N (e.g., 40)
    uint  outputWidth;      // Panel width W
    uint  outputHeight;     // Panel height H
    float principalX;       // c_x = (W - 1) * 0.5
    float principalY;       // c_y = (H - 1) * 0.5
    float halfAngleRad;     // Viewing-zone half-angle Theta in radians
    float invTanHalfAngle;  // 1.0 / tan(Theta)
    float orientation;      // rho in {-1.0, +1.0}
    float matteLinear;      // Solid linear backing color (used when bit 1 of flags is set)
    uint  flags;            // bit1: useMatteBacking
} pc;

void main()
{
    uvec3 gid = gl_GlobalInvocationID;
    if (gid.x >= pc.outputWidth || gid.y >= pc.outputHeight || gid.z >= pc.viewCount) {
        return;
    }

    float maxX = float(pc.outputWidth - 1u);
    float maxY = float(pc.outputHeight - 1u);
    float invW = 1.0 / float(pc.outputWidth);
    float invH = 1.0 / float(pc.outputHeight);

    float fView = (float(gid.z) + 0.5) / float(pc.viewCount);
    float theta = pc.orientation * (2.0 * fView - 1.0) * pc.halfAngleRad;
    float wView = tan(theta) * pc.invTanHalfAngle;

    bool useMatteBacking = (pc.flags & 2u) != 0u;
    float s = float(gid.x);

    vec3 color = vec3(0.0);
    uint startLayer = 0u;
    if (useMatteBacking) {
        color = vec3(pc.matteLinear);
    } else if (pc.layerCount > 0u) {
        vec4 g0 = geomBuffers[pc.layerGeomBuffer].entries[0u];
        float v0 = pc.principalY + (float(gid.y) - pc.principalY) * g0.x;
        float u0 = pc.principalX + (s - pc.principalX) * g0.x + wView * g0.y;
        vec2 uv0 = vec2((clamp(u0, 0.0, maxX) + 0.5) * invW, (clamp(v0, 0.0, maxY) + 0.5) * invH);
        color = textureLod(textureArrays[pc.layerTexArray], vec3(uv0, 0.0), 0.0).rgb;
        startLayer = 1u;
    }

    for (uint l = startLayer; l < pc.layerCount; ++l) {
        vec4 g = geomBuffers[pc.layerGeomBuffer].entries[l];
        float v = pc.principalY + (float(gid.y) - pc.principalY) * g.x;
        bool extendEdge = (g.z > 0.5);
        if (!extendEdge && (v < 0.0 || v > maxY)) {
            continue;
        }
        float u = pc.principalX + (s - pc.principalX) * g.x + wView * g.y;
        if (!extendEdge && (u < 0.0 || u > maxX)) {
            continue;
        }
        vec2 uv = vec2((clamp(u, 0.0, maxX) + 0.5) * invW, (clamp(v, 0.0, maxY) + 0.5) * invH);
        vec4 fg = textureLod(textureArrays[pc.layerTexArray], vec3(uv, float(l)), 0.0);
        color = fg.rgb + (1.0 - fg.a) * color;
    }

    uint dstIdx = (gid.y * pc.viewCount + gid.z) * pc.outputWidth + gid.x;
    viewBuffers[pc.viewOutBuffer].pixels[dstIdx] =
        uvec2(packHalf2x16(color.rg), packHalf2x16(vec2(color.b, 1.0)));
}
