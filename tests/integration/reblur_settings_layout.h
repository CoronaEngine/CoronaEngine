#pragma once
#include "render_core/denoiser/ReBLUR/scheduler/include/NRD.h"
#include <nlohmann/json.hpp>
#include <cstddef>

namespace reblur_packed_replay {
// Capture and playback may use different builds of NRD. Verify the captured
// ABI before decoding the raw settings into the current build's structures.
inline nlohmann::json settings_layout() {
    nlohmann::json layout{
        {"common_sizeof", sizeof(nrd::CommonSettings)},
        {"reblur_sizeof", sizeof(nrd::ReblurSettings)},
        {"hit_distance_parameters_sizeof", sizeof(nrd::HitDistanceParameters)},
        {"antilag_settings_sizeof", sizeof(nrd::ReblurAntilagSettings)}};
#define REPLAY_COMMON_OFFSET(field) layout["common_offsets"][#field] = offsetof(nrd::CommonSettings, field)
    REPLAY_COMMON_OFFSET(viewToClipMatrix); REPLAY_COMMON_OFFSET(viewToClipMatrixPrev);
    REPLAY_COMMON_OFFSET(worldToViewMatrix); REPLAY_COMMON_OFFSET(worldToViewMatrixPrev);
    REPLAY_COMMON_OFFSET(worldPrevToWorldMatrix); REPLAY_COMMON_OFFSET(motionVectorScale);
    REPLAY_COMMON_OFFSET(cameraJitter); REPLAY_COMMON_OFFSET(cameraJitterPrev);
    REPLAY_COMMON_OFFSET(resourceSize); REPLAY_COMMON_OFFSET(resourceSizePrev);
    REPLAY_COMMON_OFFSET(rectSize); REPLAY_COMMON_OFFSET(rectSizePrev);
    REPLAY_COMMON_OFFSET(viewZScale); REPLAY_COMMON_OFFSET(timeDeltaBetweenFrames);
    REPLAY_COMMON_OFFSET(denoisingRange); REPLAY_COMMON_OFFSET(disocclusionThreshold);
    REPLAY_COMMON_OFFSET(disocclusionThresholdAlternate); REPLAY_COMMON_OFFSET(cameraAttachedReflectionMaterialID);
    REPLAY_COMMON_OFFSET(strandMaterialID); REPLAY_COMMON_OFFSET(strandThickness);
    REPLAY_COMMON_OFFSET(splitScreen); REPLAY_COMMON_OFFSET(printfAt); REPLAY_COMMON_OFFSET(debug);
    REPLAY_COMMON_OFFSET(rectOrigin); REPLAY_COMMON_OFFSET(frameIndex); REPLAY_COMMON_OFFSET(accumulationMode);
    REPLAY_COMMON_OFFSET(isMotionVectorInWorldSpace); REPLAY_COMMON_OFFSET(isHistoryConfidenceAvailable);
    REPLAY_COMMON_OFFSET(isDisocclusionThresholdMixAvailable); REPLAY_COMMON_OFFSET(isBaseColorMetalnessAvailable);
    REPLAY_COMMON_OFFSET(enableValidation);
#undef REPLAY_COMMON_OFFSET
#define REPLAY_METHOD_OFFSET(field) layout["reblur_offsets"][#field] = offsetof(nrd::ReblurSettings, field)
    REPLAY_METHOD_OFFSET(hitDistanceParameters); REPLAY_METHOD_OFFSET(antilagSettings);
    REPLAY_METHOD_OFFSET(maxAccumulatedFrameNum); REPLAY_METHOD_OFFSET(maxFastAccumulatedFrameNum);
    REPLAY_METHOD_OFFSET(maxStabilizedFrameNum); REPLAY_METHOD_OFFSET(historyFixFrameNum);
    REPLAY_METHOD_OFFSET(historyFixBasePixelStride); REPLAY_METHOD_OFFSET(diffusePrepassBlurRadius);
    REPLAY_METHOD_OFFSET(specularPrepassBlurRadius); REPLAY_METHOD_OFFSET(minHitDistanceWeight);
    REPLAY_METHOD_OFFSET(minBlurRadius); REPLAY_METHOD_OFFSET(maxBlurRadius);
    REPLAY_METHOD_OFFSET(lobeAngleFraction); REPLAY_METHOD_OFFSET(roughnessFraction);
    REPLAY_METHOD_OFFSET(responsiveAccumulationRoughnessThreshold); REPLAY_METHOD_OFFSET(planeDistanceSensitivity);
    REPLAY_METHOD_OFFSET(specularProbabilityThresholdsForMvModification); REPLAY_METHOD_OFFSET(fireflySuppressorMinRelativeScale);
    REPLAY_METHOD_OFFSET(checkerboardMode); REPLAY_METHOD_OFFSET(hitDistanceReconstructionMode);
    REPLAY_METHOD_OFFSET(enableAntiFirefly); REPLAY_METHOD_OFFSET(enablePerformanceMode);
    REPLAY_METHOD_OFFSET(minMaterialForDiffuse); REPLAY_METHOD_OFFSET(minMaterialForSpecular);
    REPLAY_METHOD_OFFSET(usePrepassOnlyForSpecularMotionEstimation);
#undef REPLAY_METHOD_OFFSET
#define REPLAY_NESTED_OFFSET(group, type, field) layout[group][#field] = offsetof(type, field)
    REPLAY_NESTED_OFFSET("hit_distance_parameters_offsets", nrd::HitDistanceParameters, A);
    REPLAY_NESTED_OFFSET("hit_distance_parameters_offsets", nrd::HitDistanceParameters, B);
    REPLAY_NESTED_OFFSET("hit_distance_parameters_offsets", nrd::HitDistanceParameters, C);
    REPLAY_NESTED_OFFSET("hit_distance_parameters_offsets", nrd::HitDistanceParameters, D);
    REPLAY_NESTED_OFFSET("antilag_settings_offsets", nrd::ReblurAntilagSettings, luminanceSigmaScale);
    REPLAY_NESTED_OFFSET("antilag_settings_offsets", nrd::ReblurAntilagSettings, luminanceSensitivity);
#undef REPLAY_NESTED_OFFSET
    return layout;
}
} // namespace reblur_packed_replay
