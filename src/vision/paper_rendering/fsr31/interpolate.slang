#include "port.slang"

#define FFX_FRAMEINTERPOLATION_OPTION_INVERTED_DEPTH 1
#define FFX_FRAMEINTERPOLATION_BIND_CB_FRAMEINTERPOLATION 0
#define FFX_FRAMEINTERPOLATION_BIND_SRV_INPAINTING_PYRAMID 1
#define FFX_FRAMEINTERPOLATION_BIND_SRV_GAME_MOTION_VECTOR_FIELD_X 2
#define FFX_FRAMEINTERPOLATION_BIND_SRV_GAME_MOTION_VECTOR_FIELD_Y 3
#define FFX_FRAMEINTERPOLATION_BIND_SRV_OPTICAL_FLOW_MOTION_VECTOR_FIELD_X 4
#define FFX_FRAMEINTERPOLATION_BIND_SRV_OPTICAL_FLOW_MOTION_VECTOR_FIELD_Y 5
#define COUNTER_SPD 0
#define COUNTER_FRAME_INDEX_SINCE_LAST_RESET 1
#define ffxRound round
#define ffxBroadcast2 float2
#define FFX_TONEMAP_EPSILON 6.10e-05f

int2 InterpolationRectBase() { return int2(0); }
int2 InterpolationRectSize() { return DisplaySize(); }
int2 GetMaxRenderSize() { return RenderSize(); }
int2 GetOpticalFlowSize2() { return (DisplaySize() + 7) / 8; }
float2 GetOpticalFlowScale() { return 1.0 / float2(DisplaySize()); }
uint BackBufferTransferFunction() { return 2; }
float MinLuminance() { return 0; }
float MaxLuminance() { return 1000; }
int GetHUDLessAttachedFactor() { return 0; }
uint GetDispatchFlags() { return 0; }
float3 GetDebugBarColor() { return float3(0); }
float2 SampleDistortionField(float2 uv) { return float2(0); }
bool Reset() { return pc.c.x == 0; }

float2 Jitter() { return read4(pc.tex0.x, 1).xy; }
uint RWLoadCounter(int i) { return heap[pc.tex0.x].Load(32 + 4 * i); }
uint FrameIndexSinceLastReset() { return RWLoadCounter(COUNTER_FRAME_INDEX_SINCE_LAST_RESET); }
void StoreCounter(int i, uint value) { heap[pc.tex0.x].Store(32 + 4 * i, value); }
void AtomicIncreaseCounter(int i, out uint old) {
    DeviceMemoryBarrier();
    heap[pc.tex0.x].InterlockedAdd(32 + 4 * i, 1, old);
}
float2 LoadDilatedMotionVector(int2 p) { return read2(pc.tex0.y, 2 * low(p)); }
float LoadDilatedDepth(int2 p) { return read1(pc.tex0.y, 4 * low(p) + 2); }
float LoadReconstructedDepthPreviousFrame(int2 p) { return read1(pc.tex0.z, low(p)); }
float LoadEstimatedInterpolationFrameDepth(int2 p) { return read1(pc.tex0.w, low(p)); }
void UpdateReconstructedDepthInterpolatedFrame(int2 p, float depth) {
    uint old;
    heap[pc.tex0.w].InterlockedMax(4 * low(p), asuint(depth), old);
}

float3 LoadPreviousBackbuffer(int2 p) { return read4(pc.tex1.x, high(p)).rgb; }
float3 LoadCurrentBackbuffer(int2 p) { return read4(pc.tex1.y, high(p)).rgb; }
float4 LoadPresentBackbuffer(int2 p) { return read4(pc.tex1.y, high(p)); }
float3 SamplePreviousBackbuffer(float2 uv) {
    return bilinear(pc.tex1.x, uv * DisplaySize() - 0.5, DisplaySize()).rgb;
}
float3 SampleCurrentBackbuffer(float2 uv) {
    return bilinear(pc.tex1.y, uv * DisplaySize() - 0.5, DisplaySize()).rgb;
}

bool inside(int2 p, int2 size) { return all(p >= 0) && all(p < size); }
uint updateField(uint slot, uint index, uint2 v) {
    uint x, y;
    heap[slot].InterlockedMax(8 * index, v.x, x);
    heap[slot].InterlockedMax(8 * index + 4, v.y, y);
    return max(x, y);
}
uint2 LoadGameFieldMv(int2 p) {
    return inside(p, RenderSize()) ? heap[pc.tex1.z].Load2(8 * low(p)) : uint2(0);
}
void StoreGameMotionVectorFieldX(int2 p, uint v) { heap[pc.tex1.z].Store(8 * low(p), v); }
void StoreGameMotionVectorFieldY(int2 p, uint v) { heap[pc.tex1.z].Store(8 * low(p) + 4, v); }
uint UpdateGameMotionVectorFieldEx(int2 p, uint2 v) { return updateField(pc.tex1.z, low(p), v); }
void UpdateGameMotionVectorField(int2 p, uint2 v) { UpdateGameMotionVectorFieldEx(p, v); }
uint flowIndex(int2 p) { return clampedIndex(p, GetOpticalFlowSize2()); }
uint2 LoadOpticalFlowFieldMv(int2 p) { return heap[pc.tex1.w].Load2(8 * flowIndex(p)); }
void StoreOpticalflowMotionVectorFieldX(int2 p, uint v) {
    if (inside(p, GetOpticalFlowSize2())) heap[pc.tex1.w].Store(8 * flowIndex(p), v);
}
void StoreOpticalflowMotionVectorFieldY(int2 p, uint v) {
    if (inside(p, GetOpticalFlowSize2())) heap[pc.tex1.w].Store(8 * flowIndex(p) + 4, v);
}
void UpdateOpticalflowMotionVectorField(int2 p, uint2 v) { updateField(pc.tex1.w, flowIndex(p), v); }
void StoreDisocclusionMask(int2 p, float2 v) { write2(pc.tex2.x, low(p), saturate(v)); }
float4 SampleDisocclusionMask(float2 uv) { return float4(sample2(pc.tex2.x, uv, RenderSize()), 0, 0); }

// Both inpainting passes reuse the same mip storage, first at render size,
// then at display size. Out-of-bounds loads have texture-load zero semantics.
uint NumMips() { return pc.dims.z; }
int2 pyramidSize() { return pc.dims.w == 0 ? RenderSize() : DisplaySize(); }
uint NumWorkGroups() {
    uint2 groups = (uint2(pyramidSize()) + 63) / 64;
    return groups.x * groups.y;
}
uint2 WorkGroupOffset() { return uint2(0); }
float4 LoadInpaintingPyramid(int level, int2 p) {
    int2 size = mipSize(pyramidSize(), level);
    if (level >= NumMips() || !inside(p, size)) return float4(0);
    return read4(pc.tex2.y, mipOffset(pyramidSize(), level) + pixel(p, size.x));
}
float4 RWLoadInpaintingPyramid(int2 p, uint level) { return LoadInpaintingPyramid(level, p); }
void StoreInpaintingPyramid(int2 p, float4 v, uint level) {
    int2 size = mipSize(pyramidSize(), level);
    if (level < NumMips() && inside(p, size))
        write4(pc.tex2.y, mipOffset(pyramidSize(), level) + pixel(p, size.x), v);
}
bool HasSceneChanged() { return (heap[pc.tex2.z].Load(4) & 15) != 0; }
float2 LoadOpticalFlow(int2 p) {
    return float2(asint(heap[pc.tex2.z].Load2(8 * flowIndex(p)))) * GetOpticalFlowScale();
}
float LoadOpticalFlowConfidence(int2 p) { return 1.0; }
float4 LoadFrameInterpolationOutput(int2 p) { return read4(pc.tex2.w, high(p)); }
float4 RWLoadFrameinterpolationOutput(int2 p) { return LoadFrameInterpolationOutput(p); }
void StoreFrameinterpolationOutput(int2 p, float4 v) {
    write4(pc.tex2.w, high(p), float4(finiteColor(v.rgb), v.w));
}

#include "amd/frameinterpolation/ffx_frameinterpolation_common.h"
#if defined(MOTION_PYRAMID)
#include "amd/frameinterpolation/ffx_frameinterpolation_compute_game_vector_field_inpainting_pyramid.h"
[numthreads(256, 1, 1)]
void motionPyramid(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    computeFrameinterpolationGameVectorFieldInpaintingPyramid(group, lane);
}
#elif defined(COLOR_PYRAMID)
#include "amd/frameinterpolation/ffx_frameinterpolation_compute_inpainting_pyramid.h"
[numthreads(256, 1, 1)]
void colorPyramid(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    computeFrameinterpolationInpaintingPyramid(group, lane);
}
#else
// One lane owns the reset counters, even though setup runs for every pixel.
#define StoreCounter(i, v) if (all(iPxPos == 0)) StoreCounter(i, v)
#include "amd/frameinterpolation/ffx_frameinterpolation_setup.h"
#undef StoreCounter
#include "amd/frameinterpolation/ffx_frameinterpolation_reconstruct_previous_depth.h"
#include "amd/frameinterpolation/ffx_frameinterpolation_game_motion_vector_field.h"
#include "amd/frameinterpolation/ffx_frameinterpolation_optical_flow_vector_field.h"
#include "amd/frameinterpolation/ffx_frameinterpolation_disocclusion_mask.h"
#include "amd/frameinterpolation/ffx_frameinterpolation.h"
#include "amd/frameinterpolation/ffx_frameinterpolation_inpainting.h"

[numthreads(8, 8, 1)]
void setupInterpolation(uint3 tid : SV_DispatchThreadID) {
    if (all(int2(tid.xy) < RenderSize())) {
        write1(pc.tex0.w, low(tid.xy), 0);
        setupFrameinterpolationResources(tid.xy);
    }
}

#define INTERPOLATE_PASS(name, size, pass) \
[numthreads(8, 8, 1)] void name(uint3 tid : SV_DispatchThreadID) { \
    if (all(int2(tid.xy) < size)) pass(int2(tid.xy)); \
}
INTERPOLATE_PASS(reconstructDepth, RenderSize(), reconstructPreviousDepth)
INTERPOLATE_PASS(gameMotionField, RenderSize(), computeGameFieldMvs)
INTERPOLATE_PASS(opticalFlowField, GetOpticalFlowSize2(), computeOpticalFlowVectorField)
INTERPOLATE_PASS(disocclusionMask, RenderSize(), computeDisocclusionMask)
INTERPOLATE_PASS(interpolateFrame, DisplaySize(), computeFrameinterpolation)
[numthreads(8, 8, 1)]
void inpaint(uint3 tid : SV_DispatchThreadID) {
    if (all(int2(tid.xy) < DisplaySize())) {
        computeInpainting(tid.xy);
        write1(pc.tex2.w, 4 * high(tid.xy) + 3, 1.0);
    }
}
#endif
