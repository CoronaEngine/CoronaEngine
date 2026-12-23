#include "follow_camera.slang"

[[vk::binding(0,0)]] Sampler2D<float4> textures[];

float edge(float2 a, float2 b, float2 p) {
    return (p.x - a.x) * (b.y - a.y) - (p.y - a.y) * (b.x - a.x);
}

[shader("fragment")]
void main(float4 pixel : SV_Position, nointerpolation uint triangle : TEXCOORD0,
          out float4 outColor : SV_Target0) {
    // Overlay coverage uses the model transform. Its texture projection uses the
    // camera's orthographic view, as in the original follow-camera resolve.
    float2 screen[3], uv[3];
    float3 inverseW;
    [unroll] for (uint i = 0; i < 3; ++i) {
        uint vertex = vertexWord(3 * triangle + i);
        float3 world = mul(overlay.model, float4(positionAt(vertex), 1)).xyz;
        float4 clip = mul(overlay.viewProjection, float4(world, 1));
        inverseW[i] = 1 / clip.w;
        screen[i] = (clip.xy / clip.w * 0.5 + 0.5) * overlay.extent;
        uv[i] = uvAt(vertex);
    }
    float area = edge(screen[0], screen[1], screen[2]);
    outColor = 0;
    if (abs(area) < 1e-6) return;
    float3 weights = float3(edge(screen[1], screen[2], pixel.xy),
                            edge(screen[2], screen[0], pixel.xy),
                            edge(screen[0], screen[1], pixel.xy)) / area * inverseW;
    float sum = weights.x + weights.y + weights.z;
    if (!isfinite(sum) || abs(sum) < 1e-6) return;
    weights /= sum;
    float2 coord = weights.x * uv[0] + weights.y * uv[1] + weights.z * uv[2];
    if (!all(isfinite(coord))) return;
    outColor = overlay.tint;
    if (overlay.textured != 0) {
        uint w, h;
        textures[overlay.textureIndex].GetDimensions(w, h);
        int2 texel = min(int2(frac(coord) * float2(w, h)), int2(w, h) - 1);
        float4 sample = textures[overlay.textureIndex].Load(int3(texel, 0));
        if (all(isfinite(sample))) outColor *= sample;
    }
}
