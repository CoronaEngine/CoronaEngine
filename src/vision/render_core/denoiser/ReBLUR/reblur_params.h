#pragma once
#include "filter.h"
#include "dsl/dsl.h"
#include <stdexcept>

namespace vision::reblur::edsl {
using namespace ocarina;
// Same field order and scalar widths as upstream REBLUR_SHARED_CONSTANTS.
struct alignas(16) SharedConstants {
    float4x4 gWorldToClip{};
    float4x4 gViewToClip{};
    float4x4 gViewToWorld{};
    float4x4 gWorldToViewPrev{};
    float4x4 gWorldToClipPrev{};
    float4x4 gWorldPrevToWorld{};
    float4 gRotatorPre{};
    float4 gRotator{};
    float4 gRotatorPost{};
    float4 gFrustum{};
    float4 gFrustumPrev{};
    float4 gCameraDelta{};
    float4 gHitDistParams{};
    float4 gViewVectorWorld{};
    float4 gViewVectorWorldPrev{};
    float4 gMvScale{};
    float2 gAntilagParams{};
    float2 gResourceSize{};
    float2 gResourceSizeInv{};
    float2 gResourceSizeInvPrev{};
    float2 gRectSize{};
    float2 gRectSizeInv{};
    float2 gRectSizePrev{};
    float2 gResolutionScale{};
    float2 gResolutionScalePrev{};
    float2 gRectOffset{};
    float2 gSpecProbabilityThresholdsForMvModification{};
    float2 gJitter{};
    uint2 gPrintfAt{};
    uint2 gRectOrigin{};
    int2 gRectSizeMinusOne{};
    float gDisocclusionThreshold{};
    float gDisocclusionThresholdAlternate{};
    float gCameraAttachedReflectionMaterialID{};
    float gStrandMaterialID{};
    float gStrandThickness{};
    float gStabilizationStrength{};
    float gDebug{};
    float gOrthoMode{};
    float gUnproject{};
    float gDenoisingRange{};
    float gPlaneDistSensitivity{};
    float gFramerateScale{};
    float gMinBlurRadius{};
    float gMaxBlurRadius{};
    float gDiffPrepassBlurRadius{};
    float gSpecPrepassBlurRadius{};
    float gMaxAccumulatedFrameNum{};
    float gMaxFastAccumulatedFrameNum{};
    float gAntiFirefly{};
    float gLobeAngleFraction{};
    float gRoughnessFraction{};
    float gResponsiveAccumulationRoughnessThreshold{};
    float gHistoryFixFrameNum{};
    float gHistoryFixBasePixelStride{};
    float gMinRectDimMulUnproject{};
    float gUsePrepassNotOnlyForSpecularMotionEstimation{};
    float gSplitScreen{};
    float gSplitScreenPrev{};
    float gCheckerboardResolveAccumSpeed{};
    float gViewZScale{};
    float gFireflySuppressorMinRelativeScale{};
    float gMinHitDistanceWeight{};
    float gDiffMinMaterial{};
    float gSpecMinMaterial{};
    uint gHasHistoryConfidence{};
    uint gHasDisocclusionThresholdMix{};
    uint gDiffCheckerboard{};
    uint gSpecCheckerboard{};
    uint gFrameIndex{};
    uint gIsRectChanged{};
    uint gResetHistory{};
};
struct ImageDesc {
    // Keep both sampled and storage views until Horizon encodes this dispatch.
    ocarina::Texture2D texture;
    uint2 size{};
    ImageDesc() = default;
    ImageDesc(const ocarina::Texture2D &image, uint2 extent) : texture(image), size(extent) {}
};
struct InputImages {
    ImageDesc t0; ImageDesc t1; ImageDesc t2; ImageDesc t3; ImageDesc t4; ImageDesc t5; ImageDesc t6; ImageDesc t7; ImageDesc t8; ImageDesc t9; ImageDesc t10; ImageDesc t11; ImageDesc t12; ImageDesc t13; ImageDesc t14; ImageDesc t15; ImageDesc t16; ImageDesc t17; ImageDesc t18; ImageDesc t19;
    static constexpr uint size() { return 20u; }
    ImageDesc &operator[](uint slot) {
        switch (slot) {
            case 0u: return t0;
            case 1u: return t1;
            case 2u: return t2;
            case 3u: return t3;
            case 4u: return t4;
            case 5u: return t5;
            case 6u: return t6;
            case 7u: return t7;
            case 8u: return t8;
            case 9u: return t9;
            case 10u: return t10;
            case 11u: return t11;
            case 12u: return t12;
            case 13u: return t13;
            case 14u: return t14;
            case 15u: return t15;
            case 16u: return t16;
            case 17u: return t17;
            case 18u: return t18;
            case 19u: return t19;
            default: throw std::out_of_range("REBLUR image slot");
        }
    }
};
struct OutputImages {
    ImageDesc t0; ImageDesc t1; ImageDesc t2; ImageDesc t3; ImageDesc t4; ImageDesc t5; ImageDesc t6; ImageDesc t7;
    static constexpr uint size() { return 8u; }
    ImageDesc &operator[](uint slot) {
        switch (slot) {
            case 0u: return t0;
            case 1u: return t1;
            case 2u: return t2;
            case 3u: return t3;
            case 4u: return t4;
            case 5u: return t5;
            case 6u: return t6;
            case 7u: return t7;
            default: throw std::out_of_range("REBLUR image slot");
        }
    }
};
struct RestirComposeParam {
    ocarina::Buffer<float4> bypass, output;
    ocarina::Buffer<uint2> headers;
    uint layer{}, cache_primary{}, stacked_lobes{};
};
struct ComposeParam {
    ocarina::Buffer<float4> diffuse, specular, bypass, stable_radiance, output;
    uint layer_count{1u}, layer_index{}, layered{};
    float direct_factor{1.f};
};
struct BatchUnpackParam {
    ImageDesc diffuse0, specular0, diffuse1, specular1, diffuse2, specular2;
    ComposeParam composition;
};
struct Dispatch {
    SharedConstants constants;
    InputImages inputs;
    OutputImages outputs;
    FilterParam external;
    float4 previous_view_depth_row{};
    uint reconstruction_5x5{}, temporal_stabilization{1u};
    uint output_alias_mask{}; // bit 0: diffuse output aliases raw; bit 1: specular
    uint defer_unpack{}; // Raw D/S retire into per-layer compact guides after Pack.
    uint paired_direct{};
    uint sparse_secondary{}; // ReSTIR composition skips absent branches before reading guides.
    uint reuse_primary_guide{};
    uint reuse_invalid_inputs{}; // Compact cache and input texels still belong to the preceding plane.
    float axial_travel{};
    uint restir_layer{}; // Primary GI or standalone = 0, secondary GI = 1/2, split DI = 3.
};
}
OC_STRUCT(vision::reblur::edsl, SharedConstants, gWorldToClip, gViewToClip, gViewToWorld, gWorldToViewPrev, gWorldToClipPrev, gWorldPrevToWorld, gRotatorPre, gRotator, gRotatorPost, gFrustum, gFrustumPrev, gCameraDelta, gHitDistParams, gViewVectorWorld, gViewVectorWorldPrev, gMvScale, gAntilagParams, gResourceSize, gResourceSizeInv, gResourceSizeInvPrev, gRectSize, gRectSizeInv, gRectSizePrev, gResolutionScale, gResolutionScalePrev, gRectOffset, gSpecProbabilityThresholdsForMvModification, gJitter, gPrintfAt, gRectOrigin, gRectSizeMinusOne, gDisocclusionThreshold, gDisocclusionThresholdAlternate, gCameraAttachedReflectionMaterialID, gStrandMaterialID, gStrandThickness, gStabilizationStrength, gDebug, gOrthoMode, gUnproject, gDenoisingRange, gPlaneDistSensitivity, gFramerateScale, gMinBlurRadius, gMaxBlurRadius, gDiffPrepassBlurRadius, gSpecPrepassBlurRadius, gMaxAccumulatedFrameNum, gMaxFastAccumulatedFrameNum, gAntiFirefly, gLobeAngleFraction, gRoughnessFraction, gResponsiveAccumulationRoughnessThreshold, gHistoryFixFrameNum, gHistoryFixBasePixelStride, gMinRectDimMulUnproject, gUsePrepassNotOnlyForSpecularMotionEstimation, gSplitScreen, gSplitScreenPrev, gCheckerboardResolveAccumSpeed, gViewZScale, gFireflySuppressorMinRelativeScale, gMinHitDistanceWeight, gDiffMinMaterial, gSpecMinMaterial, gHasHistoryConfidence, gHasDisocclusionThresholdMix, gDiffCheckerboard, gSpecCheckerboard, gFrameIndex, gIsRectChanged, gResetHistory) {};
VISION_GPU_PARAMS(vision::reblur::edsl, ImageDesc, texture, size) {};
VISION_GPU_PARAMS(vision::reblur::edsl, InputImages, t0, t1, t2, t3, t4, t5, t6, t7, t8, t9, t10, t11, t12, t13, t14, t15, t16, t17, t18, t19) {};
VISION_GPU_PARAMS(vision::reblur::edsl, OutputImages, t0, t1, t2, t3, t4, t5, t6, t7) {};
VISION_GPU_PARAMS(vision::reblur::edsl, RestirComposeParam, bypass, output, headers, layer, cache_primary, stacked_lobes) {};
VISION_GPU_PARAMS(vision::reblur::edsl, ComposeParam, diffuse, specular, bypass, stable_radiance, output, layer_count, layer_index, layered, direct_factor) {};
VISION_GPU_PARAMS(vision::reblur::edsl, BatchUnpackParam, diffuse0, specular0, diffuse1, specular1, diffuse2, specular2, composition) {};
VISION_GPU_PARAMS(vision::reblur::edsl, Dispatch, constants, inputs, outputs, external, previous_view_depth_row, reconstruction_5x5, temporal_stabilization, output_alias_mask, defer_unpack, paired_direct, sparse_secondary, reuse_primary_guide, reuse_invalid_inputs, axial_travel, restir_layer) {};

namespace vision::reblur::edsl {
using PassShader = Shader<void(Dispatch)>;
// All threads in a REBLUR pass share the scheduler constants and image descriptors.
inline constexpr ShaderCompileOptions uniform_pass_options{.prefer_uniform_arguments = true};
using ComposingUnpackShader = Shader<void(Dispatch, ComposeParam)>;
using RestirUnpackShader = Shader<void(Dispatch, RestirComposeParam)>;
using BatchedUnpackShader = Shader<void(Dispatch, BatchUnpackParam)>;

// Keep graph construction on the EDSL owner thread. Workers receive a fully
// constructed kernel, never a lambda that calls Function::define_kernel.
template<class S> struct KernelJob;
template<class Signature> struct KernelJob<Shader<Signature>> {
    Kernel<Signature> kernel;
    const char *name;
    ShaderCompileOptions options{};
};
// Emit the unchanged format conversion while scene guides are still in registers.
void emit_pack_radiance(const Var<Dispatch> &p, const Int2 &position, const Float4 &diffuse_depth,
                        const Float4 &specular_roughness, Float4 diffuse, Float4 specular, bool paired = false);
void clear_pack_geometry(const Var<Dispatch> &p, const Int2 &position);
void emit_pack_pixel(const Var<Dispatch> &parameters, const Var<Guide> &guide, const Float2 &repaired_hits);
KernelJob<PassShader> make_pack();
KernelJob<PassShader> make_unpack(bool compact_guide = false);
KernelJob<ComposingUnpackShader> make_unpack_and_compose(bool compact_guide = true);
KernelJob<RestirUnpackShader> make_unpack_restir();
KernelJob<BatchedUnpackShader> make_unpack_batch();
KernelJob<PassShader> make_classify();
KernelJob<PassShader> make_reconstruction(bool is_5x5);
KernelJob<PassShader> make_prepass(bool uniform_material);
KernelJob<PassShader> make_blur(bool post, bool temporal_stabilization, bool uniform_material);
KernelJob<PassShader> make_temporal(bool uniform_material);
KernelJob<PassShader> make_history_fix(bool uniform_material);
KernelJob<PassShader> make_stabilization(bool has_base_color_metalness);
}
