// Horizon runtime descriptors. Indices are patched into the first 48 push bytes.
// Each descriptor index is uniform across the dispatch. Color storage is linear RGBA32F.
struct Parameters {
    uint4 tex0;
    uint4 tex1;
    uint4 tex2;
    uint4 dims;
    float4 a;
    float4 b;
    float4 c;
    float4 d;
};
[[vk::push_constant]] ConstantBuffer<Parameters> pc;
[[vk::binding(0, 1)]]
#ifdef PAPER_COHERENT_HEAP
globallycoherent
#endif
RWByteAddressBuffer heap[];

uint pixel(uint2 p, uint width) { return p.y * width + p.x; }
uint clampedIndex(int2 p, uint2 size) {
    return pixel(uint2(clamp(p, int2(0), int2(size) - 1)), size.x);
}
float4 read4(uint slot, uint i) { return asfloat(heap[slot].Load4(i * 16)); }
void write4(uint slot, uint i, float4 v) { heap[slot].Store4(i * 16, asuint(v)); }

float2 jitter(float4 guide) {
    uint bits = uint(guide.z);
    if (bits == 0) return float2(0);
    bits -= 1;
    return float2(bits & 2047u, bits >> 11) / 2047.0 - 0.5;
}

float4 bilinear(uint slot, float2 p, uint2 size, uint start = 0) {
    int2 q = int2(floor(p));
    float2 t = frac(p);
    float4 a = read4(slot, start + clampedIndex(q, size));
    float4 b = read4(slot, start + clampedIndex(q+int2(1, 0), size));
    float4 c = read4(slot, start + clampedIndex(q+int2(0, 1), size));
    float4 d = read4(slot, start + clampedIndex(q+int2(1, 1), size));
    return lerp(lerp(a, b, t.x), lerp(c, d, t.x), t.y);
}
