#include "../../common/raster_geometry.slang"

struct OverlayUniforms {
    column_major float4x4 model;
    column_major float4x4 viewProjection;
    float4 tint;
    float2 extent;
    uint textureIndex;
    uint textured;
};
[[vk::binding(0,3)]] ConstantBuffer<OverlayUniforms> overlay;
