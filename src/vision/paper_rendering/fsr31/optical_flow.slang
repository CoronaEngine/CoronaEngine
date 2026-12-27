#include "port.slang"

#define FFX_OPTICALFLOW_USE_MSAD4_INSTRUCTION 0
#define FFX_OPTICALFLOW_FIX_TOP_LEFT_BIAS 1
#define FFX_LOCAL_SEARCH_FALLBACK 1
#define FFX_OPTICALFLOW_THREAD_GROUP_WIDTH 4
#define FFX_OPTICALFLOW_THREAD_GROUP_HEIGHT 4
#define FFX_OPTICALFLOW_THREAD_GROUP_DEPTH 4
#include "amd/opticalflow/ffx_opticalflow_common.h"

uint OpticalFlowPyramidLevel() { return pc.dims.z; }
uint OpticalFlowPyramidLevelCount() { return pc.dims.w; }
uint NumWorkGroups() {
    uint2 groups = (uint2(DisplaySize()) + 63) / 64;
    return groups.x * groups.y;
}
bool resetFlow() { return pc.c.x == 0; }
int2 flowSize(uint level) { return (((DisplaySize() + 7) / 8 - 1) >> level) + 1; }
int2 lumaSize(uint level) { return max(DisplaySize() >> level, int2(1)); }
uint lumaIndex(int2 p, uint level) {
    uint offset = level == 0 ? 0 : DisplaySize().x * DisplaySize().y + mipOffset(DisplaySize(), level - 1);
    return offset + clampedIndex(p, lumaSize(level));
}
uint BackbufferTransferFunction() { return 2; } // Linear scRGB.
float2 MinMaxLuminance() { return float2(0, 1000); }
float4 LoadInputColor(int2 p) { return clamp(read4(pc.tex0.x, high(p)), 0.0, MinMaxLuminance().y / 80.0); }
void StoreOpticalFlowInput(int2 p, uint value) {
    if (inside(p, DisplaySize())) heap[pc.tex0.y].Store(4 * high(p), min(value, 255u));
}
uint LoadRwOpticalFlowInput(int2 p) { return heap[pc.tex0.y].Load(4 * high(p)); }
void SPD_SetMipmap(int2 p, int index, float v) {
    uint level = uint(index) + 1;
    if (inside(p, lumaSize(level))) heap[pc.tex0.y].Store(4 * lumaIndex(p, level), uint(v));
}
uint LoadOpticalFlowInput(int2 p) {
    return heap[pc.tex0.y].Load(4 * lumaIndex(p, OpticalFlowPyramidLevel()));
}
uint packedLuma(uint slot, int2 p) {
    uint level = OpticalFlowPyramidLevel();
    int2 size = lumaSize(level);
    if (size.x < 4) {
        uint luma = 0;
        for (int i = 0; i < 4; ++i)
            luma |= heap[slot].Load(4 * lumaIndex(p + int2(i, 0), level)) << (8 * i);
        return luma;
    }
    int2 q = clamp(p, int2(0), size - int2(4, 1));
    uint4 v = heap[slot].Load4(4 * lumaIndex(q, level));
    return GetPackedLuma(size.x, p.x, v.x, v.y, v.z, v.w);
}
uint LoadFirstImagePackedLuma(int2 p) { return packedLuma(pc.tex0.y, p); }
uint LoadSecondImagePackedLuma(int2 p) { return packedLuma(pc.tex0.z, p); }

// Alternate raw and filtered histogram pairs. Each of the three shift groups
// reads the same immutable inputs while the central group writes next frame's data.
static const uint histogramBins = 9 * 256;
uint LoadRwSCDHistogram(int i) { return heap[pc.tex1.x].Load(4 * i); }
void StoreSCDHistogram(int i, uint v) { heap[pc.tex1.y].Store(4 * i, v); }
void AtomicIncrementSCDHistogram(int i, uint v) {
    uint previous;
    heap[pc.tex1.x].InterlockedAdd(4 * i, v, previous);
}
float LoadRwSCDPreviousHistogram(int i) {
    return resetFlow() ? 1.0 / 256.0 : read1(pc.tex1.y, histogramBins + i);
}
void StoreSCDPreviousHistogram(int i, float v) { write1(pc.tex1.x, histogramBins + i, v); }
uint LoadRwSCDOutput(int i) { return heap[pc.tex0.w].Load(4 * i); }
void StoreSCDOutput(int i, uint v) { heap[pc.tex0.w].Store(4 * i, v); }
uint AtomicIncrementSCDOutput(int i, uint v) {
    uint old;
    if (i == SCD_OUTPUT_COMPLETED_WORKGROUPS_SLOT) DeviceMemoryBarrier();
    heap[pc.tex0.w].InterlockedAdd(4 * i, v, old);
    return old;
}
uint LoadRwSCDTemp(int i) { return LoadRwSCDOutput(i + 3); }
void AtomicIncrementSCDTemp(int i, uint v) { AtomicIncrementSCDOutput(i + 3, v); }
void ResetSCDTemp() {
    // The counters start at byte 12, which is not aligned for a uint3 store.
    [unroll] for (int i = 0; i < 3; ++i) StoreSCDOutput(i + 3, 0);
}
bool CrossedSceneChangeThreshold(float v) { return !resetFlow() && v > 0.45; }
bool IsSceneChanged() { return (LoadRwSCDOutput(SCD_OUTPUT_HISTORY_BITS_SLOT) & 15) != 0; }

int2 vectorAt(uint slot, int2 p) {
    int2 size = flowSize(OpticalFlowPyramidLevel());
    return inside(p, size) ? asint(heap[slot].Load2(8 * pixel(p, size.x))) : int2(0);
}
int2 LoadPreviousOpticalFlow(int2 p) { return vectorAt(pc.tex1.z, p); }
int2 LoadRwOpticalFlow(int2 p) { return vectorAt(pc.tex1.z, p); }
int2 LoadOpticalFlow(int2 p) { return vectorAt(pc.tex1.z, p); }
void writeVector(int2 p, int2 v, uint level) {
    int2 size = flowSize(level);
    if (inside(p, size)) heap[pc.tex1.w].Store2(8 * pixel(p, size.x), asuint(v));
}
void StoreOpticalFlow(int2 p, int2 v) { writeVector(p, v, OpticalFlowPyramidLevel()); }
void StoreOpticalFlowNextLevel(int2 p, int2 v) { writeVector(p, v, OpticalFlowPyramidLevel() - 1); }

#include "amd/opticalflow/ffx_opticalflow_prepare_luma.h"
#include "amd/opticalflow/ffx_opticalflow_compute_luminance_pyramid.h"
#include "amd/opticalflow/ffx_opticalflow_generate_scd_histogram.h"
#include "amd/opticalflow/ffx_opticalflow_compute_scd_divergence.h"
// The SDK combines two 32-lane waves or assumes one 64-lane wave. Reduce the
// entire search group so the physical subgroup width does not affect the result.
static const uint searchGroupSize = 64;
groupshared uint searchReduction;
uint reduceSearchGroup(uint value, uint lane, bool findMin) {
    if (lane == 0) searchReduction = findMin ? 0xffffffffu : 0u;
    GroupMemoryBarrierWithGroupSync();
    if (findMin) InterlockedMin(searchReduction, value);
    else InterlockedAdd(searchReduction, value);
    GroupMemoryBarrierWithGroupSync();
    uint result = searchReduction;
    GroupMemoryBarrierWithGroupSync();
    return result;
}

#define ffxWaveSum(v) reduceSearchGroup(v, iLocalIndex, false)
#define ffxWaveMin(v) reduceSearchGroup(v, iLocalIndex, true)
#define ffxWaveLaneCount() searchGroupSize
#define ffxWaveIsFirstLane() (iLocalIndex == 0)
#define StoreOpticalFlow(p,v) if (iLocalIndex == 0 || IsSceneChanged()) writeVector(p, v, OpticalFlowPyramidLevel())
#include "amd/opticalflow/ffx_opticalflow_compute_optical_flow_v5.h"
#undef StoreOpticalFlow
#undef ffxWaveSum
#undef ffxWaveMin
#undef ffxWaveLaneCount
#undef ffxWaveIsFirstLane
#include "amd/opticalflow/ffx_opticalflow_filter_optical_flow_v5.h"
#include "amd/opticalflow/ffx_opticalflow_scale_optical_flow_advanced_v5.h"

[numthreads(16, 16, 1)]
void flowLuma(uint3 tid : SV_DispatchThreadID, uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    PrepareLuma(tid.xy, lane);
    if (resetFlow() && all(group.xy == 0)) {
        for (uint i = lane; i < histogramBins; i += 256) heap[pc.tex1.x].Store(4 * i, 0);
        if (lane < 6) StoreSCDOutput(lane, 0);
    }
}
[numthreads(256, 1, 1)]
void flowPyramid(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    ComputeOpticalFlowInputPyramid(group.xy, lane);
}
[numthreads(32, 8, 1)]
void flowHistogram(uint3 tid : SV_DispatchThreadID, uint3 local : SV_GroupThreadID,
                   uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    GenerateSceneChangeDetectionHistogram(tid, local.xy, lane, group.xy, int2(32, 8));
}
[numthreads(256, 1, 1)]
void sceneChange(uint3 tid : SV_DispatchThreadID, uint3 local : SV_GroupThreadID,
                 uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    ComputeSCDHistogramsDivergence(tid, local.xy, lane, group.xy, int2(256, 1));
}
[numthreads(searchGroupSize, 1, 1)]
void searchFlow(uint3 tid : SV_DispatchThreadID, uint3 local : SV_GroupThreadID,
                uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    ComputeOpticalFlowAdvanced(tid.xy, local.xy, group.xy, lane);
}
[numthreads(16, 4, 1)]
void filterFlow(uint3 tid : SV_DispatchThreadID, uint3 local : SV_GroupThreadID,
                uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    FilterOpticalFlow(tid.xy, local.xy, group.xy, lane);
}
[numthreads(4, 4, 4)]
void scaleFlow(uint3 tid : SV_DispatchThreadID, uint3 local : SV_GroupThreadID) {
    if (!IsSceneChanged()) ScaleOpticalFlowAdvanced(tid, local);
}
