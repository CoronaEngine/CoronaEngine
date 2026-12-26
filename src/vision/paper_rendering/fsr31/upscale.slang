#include "port.slang"

#define FFX_FSR3UPSCALER_OPTION_INVERTED_DEPTH 1
#define FFX_FSR3UPSCALER_OPTION_LOW_RESOLUTION_MOTION_VECTORS 1
#define FFX_FSR3UPSCALER_OPTION_HDR_COLOR_INPUT 1
#define FFX_FSR3UPSCALER_BIND_SRV_FRAME_INFO 0
#define FFX_FSR3UPSCALER_OPTION_APPLY_SHARPENING 0
#define FFX_FSR3UPSCALER_OPTION_REPROJECT_SAMPLERS_USE_DATA_HALF 0
#define __XBATG_EXTRA_16_BIT_OPTIMISATION 0

int2 PreviousFrameRenderSize() { return RenderSize(); }
int2 MaxRenderSize() { return RenderSize(); }
int2 UpscaleSize() { return DisplaySize(); }
int2 PreviousFrameUpscaleSize() { return DisplaySize(); }
int2 MaxUpscaleSize() { return DisplaySize(); }
float FrameIndex() { return float(pc.dims.w); }
float JitterSequenceLength() { return pc.b.w; }
float DeltaTime() { return pc.b.z; }
float DeltaPreExposure() { return 1.0; }
float VelocityFactor() { return 1.0; }
float AccumulationAddedPerFrame() { return 1.0 / 3.0; }
float MinDisocclusionAccumulation() { return -1.0 / 3.0; }

float4 FrameInfo() { return read4(pc.tex0.x, 0); }
float Exposure() { return FrameInfo().x; }
float2 Jitter() { return read4(pc.tex0.x, 1).xy; }
float2 PreviousFrameJitter() { return read4(pc.tex0.x, 1).zw; }
#include "amd/fsr3upscaler/ffx_fsr3upscaler_common.h"

float4 guide(int2 p) { return read4(pc.tex1.x, low(p)); }
float3 LoadInputColor(int2 p) { return finiteColor(read4(pc.tex0.w, low(p)).rgb); }
float LoadInputDepth(int2 p) {
    float4 g = guide(p);
    float2 ndc = (float2(p) + 0.5 + jitter(g)) * (2.0 / RenderSize()) - 1.0;
    float2 xy = ndc * pc.a.zw;
    // Convert the ray length to reversed projection depth. Zero denotes sky.
    float invZ = sqrt(1.0 + dot(xy, xy)) / max(g.w, 1e-6);
    return (g.w > 0 && isfinite(g.w)) ? saturate(pc.b.x + pc.b.y * invZ) : 0;
}
float2 LoadInputMotionVector(int2 p) {
    float2 mv = -guide(p).xy / RenderSize();
    return all(isfinite(mv)) ? clamp(mv, -2.0, 2.0) : float2(2);
}
void StoreReconstructedDepth(int2 p, float z) {
    uint original;
    heap[pc.tex1.y].InterlockedMax(4 * low(p), asuint(z), original);
}
float LoadReconstructedPrevDepth(int2 p) { return read1(pc.tex1.y, low(p)); }

// The dilated vectors and both depth extents share one float4 per render pixel.
void StoreDilatedMotionVector(int2 p, float2 mv) { write2(pc.tex0.y, 2 * low(p), mv); }
void StoreDilatedDepth(int2 p, float z) { write1(pc.tex0.y, 4 * low(p) + 2, z); }
void StoreFarthestDepth(int2 p, float z) { write1(pc.tex0.y, 4 * low(p) + 3, z); }
float2 LoadDilatedMotionVector(int2 p) { return read2(pc.tex0.y, 2 * low(p)); }
float LoadDilatedDepth(int2 p) { return read1(pc.tex0.y, 4 * low(p) + 2); }
float LoadFarthestDepth(int2 p) { return read1(pc.tex0.y, 4 * low(p) + 3); }
void StoreCurrentLuma(int2 p, float value) { write1(pc.tex0.z, low(p), value); }
float LoadCurrentLuma(int2 p) {
#ifdef LUMA_PYRAMID
    if (!IsOnScreen(p, RenderSize())) return 0;
#endif
    return read1(pc.tex0.z, low(p));
}
float LoadPreviousLuma(int2 p) { return read1(pc.tex2.w, low(p)); }
float SampleCurrentLuma(float2 uv) { return sample1(pc.tex0.z, uv, RenderSize()); }
int2 GetFarthestDepthMip1ResourceDimensions() { return mipSize(RenderSize(), 0); }
void StoreFarthestDepthMip1(int2 p, float z) {
    int2 size = GetFarthestDepthMip1ResourceDimensions();
    if (IsOnScreen(p, size)) write1(pc.tex1.x, pixel(p, size.x), z);
}
float SampleFarthestDepthMip1(float2 uv) {
    return sample1(pc.tex1.x, uv, GetFarthestDepthMip1ResourceDimensions());
}
int2 GetSPDMipDimensions(uint level) { return mipSize(RenderSize(), level); }
float2 SampleSPDMipLevel(float2 uv, uint level) {
    return sample2(pc.tex0.w, uv, GetSPDMipDimensions(level), mipOffset(RenderSize(), level));
}
void StoreShadingChange(int2 p, float v) { write1(pc.tex1.z, pixel(p, ShadingChangeRenderSize().x), v); }
float SampleShadingChange(float2 uv) { return sample1(pc.tex1.z, uv, ShadingChangeRenderSize()); }

// Vision has no separate translucent or reactive surface buffers.
float LoadReactiveMask(int2 p) { return 0; }
int2 GetTransparencyAndCompositionMaskResourceDimensions() { return RenderSize(); }
float SampleTransparencyAndCompositionMask(float2 uv) { return 0; }
void StoreDilatedReactiveMasks(int2 p, float4 v) { write4(pc.tex1.w, low(p), saturate(v)); }
float4 SampleDilatedReactiveMasks(float2 uv) {
    return bilinear(pc.tex1.w, uv * RenderSize() - 0.5, RenderSize());
}
void StoreNewLocks(int2 p, float v) {
    if (IsOnScreen(p, UpscaleSize())) write1(pc.tex2.x, high(p), saturate(v));
}
float LoadRwNewLocks(int2 p) { return read1(pc.tex2.x, high(p)); }

// The two history slots are rebound for accumulation, luma and scene color.
float SampleAccumulation(float2 uv) { return sample1(pc.tex2.y, uv, RenderSize()); }
void StoreAccumulation(int2 p, float v) { write1(pc.tex2.z, low(p), saturate(v)); }
float4 SampleLumaHistory(float2 uv) { return bilinear(pc.tex2.y, uv * RenderSize() - 0.5, RenderSize()); }
void StoreLumaHistory(int2 p, float4 v) { write4(pc.tex2.z, low(p), v); }
void StoreLumaInstability(int2 p, float v) { write1(pc.tex1.z, low(p), saturate(v)); }
float SampleLumaInstability(float2 uv) { return sample1(pc.tex1.z, uv, RenderSize()); }
float4 LoadHistory(int2 p) { return read4(pc.tex2.y, high(p)); }
void StoreInternalColorAndWeight(int2 p, float4 v) {
    write4(pc.tex2.z, high(p), float4(finiteColor(v.rgb), isfinite(v.w) ? v.w : 0));
}
void StoreUpscaledOutput(int2 p, float3 rgb) { write4(pc.tex1.y, high(p), float4(finiteColor(rgb), 1)); }

#if defined(LUMA_PYRAMID) || defined(SHADING_PYRAMID)
uint MipCount() { return pc.dims.z; }
uint NumWorkGroups() { return ((pc.dims.x + 63) >> 6) * ((pc.dims.y + 63) >> 6); }
uint2 WorkGroupOffset() { return uint2(0); }
float4 LoadFrameInfo() { return FrameInfo(); }
void StoreFrameInfo(float4 info) { write4(pc.tex0.x, 0, info); }
#ifdef LUMA_PYRAMID
// Preserve partial 64x64 tiles. SPD's final square reduction must divide
// the sums by the actual number of pixels, including on portrait views.
int2 tileCount() { return (RenderSize() + 63) / 64; }
float2 RWLoadPyramid(int2 p, uint level) {
    if (!IsOnScreen(p, tileCount())) return float2(0);
    float2 value = read2(pc.tex0.w, pixel(p, tileCount().x));
    int2 valid = min(RenderSize() - p * 64, int2(64));
    value.x -= FSR3UPSCALER_EPSILON * (1.0 - valid.x * valid.y / 4096.0);
    float padded = float(1u << MipCount());
    return value * (padded * padded / (RenderSize().x * RenderSize().y));
}
void StorePyramid(int2 p, float2 value, uint level) {
    if (IsOnScreen(p, tileCount())) write2(pc.tex0.w, pixel(p, tileCount().x), value);
}
#else
float2 RWLoadPyramid(int2 p, uint level) {
    return read2(pc.tex0.w, mipOffset(RenderSize(), level) + clampedIndex(p, GetSPDMipDimensions(level)));
}
void StorePyramid(int2 p, float2 value, uint level) {
    int2 size = GetSPDMipDimensions(level);
    if (level < MipCount() && IsOnScreen(p, size))
        write2(pc.tex0.w, mipOffset(RenderSize(), level) + pixel(p, size.x), value);
}
#endif
void SPD_IncreaseAtomicCounter(inout uint counter) {
    DeviceMemoryBarrier();
    heap[pc.tex0.x].InterlockedAdd(32, 1, counter);
}
void SPD_ResetAtomicCounter() { heap[pc.tex0.x].Store(32, 0); }

#ifdef LUMA_PYRAMID
// Keep the unclamped coordinate so LoadCurrentLuma can reject padding.
#define ClampLoad(p, offset, size) ((p) + (offset))
#include "amd/fsr3upscaler/ffx_fsr3upscaler_luma_pyramid.h"
#undef ClampLoad
[numthreads(256, 1, 1)]
void lumaPyramid(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    ComputeAutoExposure(group, lane);
}
#else
#include "amd/fsr3upscaler/ffx_fsr3upscaler_shading_change_pyramid.h"
[numthreads(256, 1, 1)]
void shadingPyramid(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    ComputeShadingChangePyramid(group, lane);
}
#endif
#else
#include "amd/fsr3upscaler/ffx_fsr3upscaler_prepare_inputs.h"
#include "amd/fsr3upscaler/ffx_fsr3upscaler_shading_change.h"
#include "amd/fsr3upscaler/ffx_fsr3upscaler_prepare_reactivity.h"
#include "amd/fsr3upscaler/ffx_fsr3upscaler_luma_instability.h"
#include "amd/fsr3upscaler/ffx_fsr3upscaler_sample.h"
float SampleLanczos2Weight(float x) { return Lanczos2(x); }
#include "amd/fsr3upscaler/ffx_fsr3upscaler_upsample.h"
#include "amd/fsr3upscaler/ffx_fsr3upscaler_reproject.h"
#include "amd/fsr3upscaler/ffx_fsr3upscaler_accumulate.h"

[numthreads(8, 8, 1)]
void beginFrame(uint3 tid : SV_DispatchThreadID) {
    int2 p = int2(tid.xy);
    if (IsOnScreen(p, RenderSize())) {
        write1(pc.tex1.y, low(p), 0);
        if (FrameIndex() == 0) {
            write1(pc.tex2.w, low(p), 0);
            write1(pc.tex2.y, low(p), 0);
            write4(pc.tex2.z, low(p), float4(0));
        }
    }
    if (FrameIndex() == 0 && IsOnScreen(p, UpscaleSize())) {
        StoreNewLocks(p, 0);
        write4(pc.tex0.w, high(p), float4(0));
    }
    if (all(p == 0)) {
        // The camera moves its sample position. AMD specifies projection displacement.
        float2 j = -jitter(guide(0));
        float2 prev = FrameIndex() == 0 ? j : Jitter();
        if (FrameIndex() == 0) write4(pc.tex0.x, 0, float4(1, 1e8, 0, 0));
        write4(pc.tex0.x, 1, float4(j, prev));
        heap[pc.tex0.x].Store(32, 0);
    }
}

#define UPSCALE_PASS(name, size, pass) \
[numthreads(8, 8, 1)] void name(uint3 tid : SV_DispatchThreadID) { \
    if (all(int2(tid.xy) < size)) pass(int2(tid.xy)); \
}
UPSCALE_PASS(prepareInputs, RenderSize(), PrepareInputs)
UPSCALE_PASS(shadingChange, ShadingChangeRenderSize(), ShadingChange)
UPSCALE_PASS(prepareReactivity, RenderSize(), PrepareReactivity)
UPSCALE_PASS(lumaInstability, RenderSize(), LumaInstability)
UPSCALE_PASS(accumulate, UpscaleSize(), Accumulate)
#endif
