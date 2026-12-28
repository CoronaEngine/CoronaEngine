// Horizon's FP32 interface to the AMD FidelityFX SDK v1.1.4 GPU headers.
#include "../common.slang"

#define FFX_GPU 1
#define FFX_HLSL 1
#define FFX_HALF 0
#define FFX_SPD_NO_WAVE_OPERATIONS 1
#define FFX_PARAMETER_IN in
#define FFX_PARAMETER_OUT out
#define FFX_PARAMETER_INOUT inout
#define FFX_STATIC static
#define FFX_GROUPSHARED groupshared
#define FFX_GROUP_MEMORY_BARRIER GroupMemoryBarrierWithGroupSync()
#define FFX_UNROLL [unroll]
#define FFX_FALSE false
#define FfxBoolean bool
#define FfxFloat32 float
#define FfxFloat32x2 float2
#define FfxFloat32x3 float3
#define FfxFloat32x4 float4
#define FfxUInt32 uint
#define FfxUInt32x2 uint2
#define FfxUInt32x3 uint3
#define FfxUInt32x4 uint4
#define FfxInt32 int
#define FfxInt32x2 int2
#define FfxInt32x3 int3
#define FFX_MIN16_I2 int2
#define FFX_MIN16_F float
#define FFX_MIN16_F2 float2
#define FFX_MIN16_F3 float3
#define FFX_MIN16_F4 float4
#define FFX_BROADCAST_FLOAT32X2 float2
#define FFX_GREATER_THAN(x,y) ((x) > (y))
#define FFX_GREATER_THAN_EQUAL(x,y) ((x) >= (y))
#define FFX_LESS_THAN(x,y) ((x) < (y))
#define FFX_NOT_EQUAL(x,y) ((x) != (y))
#define FFX_EQUAL(x,y) ((x) == (y))
#define ffxFract frac
#define ffxMin min
#define ffxMax max
#define ffxPow pow
#define ffxLerp lerp
#define ffxSaturate saturate
#define ffxAsUInt32 asuint
#define ffxBroadcast3 float3
#define ffxBroadcast4 uint4

// Convert the packed motion field without requiring native 16-bit arithmetic.
uint ffxF32ToF16(float v) { return packHalf2x16(float2(v, 0.0)); }
float2 ffxUnpackF32(uint v) {
    // Decode binary16 in 32-bit lanes. Some software Vulkan drivers emit
    // unsupported half instructions for UnpackHalf2x16 on CPUs without F16C.
    uint2 h = uint2(v, v >> 16);
    uint2 magnitude = h & 0x7fffu;
    uint2 bias = select(magnitude < 0x7c00u, 127u - 15u, 255u - 31u);
    uint2 normal = (magnitude << 13) + (bias << 23);
    uint2 subnormal = asuint(float2(magnitude) * (1.0 / 16777216.0));
    return asfloat(((h & 0x8000u) << 16) | select(magnitude < 0x400u, subnormal, normal));
}
float3 ffxLinearFromSrgb(float3 x) {
    return select(x <= 0.04045, x / 12.92, pow((x + 0.055) / 1.055, 2.4));
}
float3 ffxLinearFromPQ(float3 x) {
    float3 e = pow(x, 32.0 / 2523.0);
    return pow(max(e - 3424.0 / 4096.0, 0.0) / (2413.0 / 128.0 - 2392.0 / 128.0 * e), 16384.0 / 2610.0);
}

uint2 ffxRemapForWaveReduction(uint lane) {
    return uint2((lane & 1) | ((lane >> 2) & 6), ((lane >> 1) & 3) | ((lane >> 3) & 4));
}

int2 RenderSize() { return int2(pc.dims.xy); }
int2 DisplaySize() { return int2(pc.a.xy); }
bool inside(int2 p, int2 size) { return all(p >= 0) && all(p < size); }
uint low(int2 p) { return clampedIndex(p, pc.dims.xy); }
uint high(int2 p) { return clampedIndex(p, uint2(DisplaySize())); }
float4 DeviceToViewSpaceTransformFactors() { return float4(pc.b.xy, pc.a.zw); }
float ViewSpaceToMetersFactor() { return 1.0; }
float TanHalfFoV() { return pc.a.z; }
float2 DownscaleFactor() { return float2(RenderSize()) / float2(DisplaySize()); }
float3 finiteColor(float3 rgb) {
    return all(isfinite(rgb)) ? clamp(rgb, 0.0, 65504.0) : float3(0);
}

float read1(uint slot, uint i) { return asfloat(heap[slot].Load(4 * i)); }
void write1(uint slot, uint i, float value) { heap[slot].Store(4 * i, asuint(value)); }
float2 read2(uint slot, uint i) { return asfloat(heap[slot].Load2(8 * i)); }
void write2(uint slot, uint i, float2 value) { heap[slot].Store2(8 * i, asuint(value)); }

#define DEFINE_LINEAR_SAMPLE(T, sampleName, readValue) \
T sampleName(uint slot, float2 uv, int2 size, uint start = 0) { \
    float2 pos = uv * size - 0.5; \
    int2 p = int2(floor(pos)); \
    float2 w = frac(pos); \
    T a = readValue(slot, start + clampedIndex(p, size)); \
    T b = readValue(slot, start + clampedIndex(p + int2(1, 0), size)); \
    T c = readValue(slot, start + clampedIndex(p + int2(0, 1), size)); \
    T d = readValue(slot, start + clampedIndex(p + 1, size)); \
    return lerp(lerp(a, b, w.x), lerp(c, d, w.x), w.y); \
}
DEFINE_LINEAR_SAMPLE(float, sample1, read1)
DEFINE_LINEAR_SAMPLE(float2, sample2, read2)

int2 mipSize(int2 base, uint level) { return max(base >> (level + 1), int2(1)); }
uint mipOffset(int2 base, uint level) {
    uint result = 0;
    for (uint i = 0; i < level; ++i) {
        int2 size = mipSize(base, i);
        result += size.x * size.y;
    }
    return result;
}

#define FSR31_PASS(name, size, pass) \
[numthreads(8, 8, 1)] void name(uint3 tid : SV_DispatchThreadID) { \
    if (all(int2(tid.xy) < size)) pass(int2(tid.xy)); \
}
