#pragma once

// CPU-only constant-buffer layout, extracted from the 4.14.3 reference. No GPU shader code.
#define REBLUR_ACCUMSPEED_BITS                                  6
#define REBLUR_MAX_ACCUM_FRAME_NUM                              ( ( 1 << REBLUR_ACCUMSPEED_BITS ) - 1 )

#define REBLUR_SHARED_CONSTANTS \
    REBLUR_CONSTANT( float4x4, gWorldToClip ) \
    REBLUR_CONSTANT( float4x4, gViewToClip ) \
    REBLUR_CONSTANT( float4x4, gViewToWorld ) \
    REBLUR_CONSTANT( float4x4, gWorldToViewPrev ) \
    REBLUR_CONSTANT( float4x4, gWorldToClipPrev ) \
    REBLUR_CONSTANT( float4x4, gWorldPrevToWorld ) \
    REBLUR_CONSTANT( float4, gRotatorPre ) \
    REBLUR_CONSTANT( float4, gRotator ) \
    REBLUR_CONSTANT( float4, gRotatorPost ) \
    REBLUR_CONSTANT( float4, gFrustum ) \
    REBLUR_CONSTANT( float4, gFrustumPrev ) \
    REBLUR_CONSTANT( float4, gCameraDelta ) \
    REBLUR_CONSTANT( float4, gHitDistParams ) \
    REBLUR_CONSTANT( float4, gViewVectorWorld ) \
    REBLUR_CONSTANT( float4, gViewVectorWorldPrev ) \
    REBLUR_CONSTANT( float4, gMvScale ) \
    REBLUR_CONSTANT( float2, gAntilagParams ) \
    REBLUR_CONSTANT( float2, gResourceSize ) \
    REBLUR_CONSTANT( float2, gResourceSizeInv ) \
    REBLUR_CONSTANT( float2, gResourceSizeInvPrev ) \
    REBLUR_CONSTANT( float2, gRectSize ) \
    REBLUR_CONSTANT( float2, gRectSizeInv ) \
    REBLUR_CONSTANT( float2, gRectSizePrev ) \
    REBLUR_CONSTANT( float2, gResolutionScale ) \
    REBLUR_CONSTANT( float2, gResolutionScalePrev ) \
    REBLUR_CONSTANT( float2, gRectOffset ) \
    REBLUR_CONSTANT( float2, gSpecProbabilityThresholdsForMvModification ) \
    REBLUR_CONSTANT( float2, gJitter ) \
    REBLUR_CONSTANT( uint2, gPrintfAt ) \
    REBLUR_CONSTANT( uint2, gRectOrigin ) \
    REBLUR_CONSTANT( int2, gRectSizeMinusOne ) \
    REBLUR_CONSTANT( float, gDisocclusionThreshold ) \
    REBLUR_CONSTANT( float, gDisocclusionThresholdAlternate ) \
    REBLUR_CONSTANT( float, gCameraAttachedReflectionMaterialID ) \
    REBLUR_CONSTANT( float, gStrandMaterialID ) \
    REBLUR_CONSTANT( float, gStrandThickness ) \
    REBLUR_CONSTANT( float, gStabilizationStrength ) \
    REBLUR_CONSTANT( float, gDebug ) \
    REBLUR_CONSTANT( float, gOrthoMode ) \
    REBLUR_CONSTANT( float, gUnproject ) \
    REBLUR_CONSTANT( float, gDenoisingRange ) \
    REBLUR_CONSTANT( float, gPlaneDistSensitivity ) \
    REBLUR_CONSTANT( float, gFramerateScale ) \
    REBLUR_CONSTANT( float, gMinBlurRadius ) \
    REBLUR_CONSTANT( float, gMaxBlurRadius ) \
    REBLUR_CONSTANT( float, gDiffPrepassBlurRadius ) \
    REBLUR_CONSTANT( float, gSpecPrepassBlurRadius ) \
    REBLUR_CONSTANT( float, gMaxAccumulatedFrameNum ) \
    REBLUR_CONSTANT( float, gMaxFastAccumulatedFrameNum ) \
    REBLUR_CONSTANT( float, gAntiFirefly ) \
    REBLUR_CONSTANT( float, gLobeAngleFraction ) \
    REBLUR_CONSTANT( float, gRoughnessFraction ) \
    REBLUR_CONSTANT( float, gResponsiveAccumulationRoughnessThreshold ) \
    REBLUR_CONSTANT( float, gHistoryFixFrameNum ) \
    REBLUR_CONSTANT( float, gHistoryFixBasePixelStride ) \
    REBLUR_CONSTANT( float, gMinRectDimMulUnproject ) \
    REBLUR_CONSTANT( float, gUsePrepassNotOnlyForSpecularMotionEstimation ) \
    REBLUR_CONSTANT( float, gSplitScreen ) \
    REBLUR_CONSTANT( float, gSplitScreenPrev ) \
    REBLUR_CONSTANT( float, gCheckerboardResolveAccumSpeed ) \
    REBLUR_CONSTANT( float, gViewZScale ) \
    REBLUR_CONSTANT( float, gFireflySuppressorMinRelativeScale ) \
    REBLUR_CONSTANT( float, gMinHitDistanceWeight ) \
    REBLUR_CONSTANT( float, gDiffMinMaterial ) \
    REBLUR_CONSTANT( float, gSpecMinMaterial ) \
    REBLUR_CONSTANT( uint, gHasHistoryConfidence ) \
    REBLUR_CONSTANT( uint, gHasDisocclusionThresholdMix ) \
    REBLUR_CONSTANT( uint, gDiffCheckerboard ) \
    REBLUR_CONSTANT( uint, gSpecCheckerboard ) \
    REBLUR_CONSTANT( uint, gFrameIndex ) \
    REBLUR_CONSTANT( uint, gIsRectChanged ) \
    REBLUR_CONSTANT( uint, gResetHistory )

