struct GeometryPush {
    uint vertices;
    uint indices;
    uint strideWords;
    uint indexBytes;
};
[[vk::push_constant]] ConstantBuffer<GeometryPush> geometry;
[[vk::binding(0,1)]] StructuredBuffer<uint> buffers[];

// Both stages pull the same triangle corners from a single resident mesh.
uint vertexWord(uint corner) {
    uint index;
    if (geometry.indexBytes == 2) {
        uint pair = buffers[geometry.indices][corner >> 1];
        index = (pair >> ((corner & 1) * 16)) & 65535;
    } else {
        index = buffers[geometry.indices][corner];
    }
    return index * geometry.strideWords;
}

float3 positionAt(uint word) {
    return asfloat(uint3(buffers[geometry.vertices][word], buffers[geometry.vertices][word + 1],
                         buffers[geometry.vertices][word + 2]));
}

float2 uvAt(uint word) {
    return asfloat(uint2(buffers[geometry.vertices][word + 6], buffers[geometry.vertices][word + 7]));
}

struct OverlayUniforms {
    column_major float4x4 model;
    column_major float4x4 viewProjection;
    float4 tint;
    float2 extent;
    uint textureIndex;
    uint textured;
};
[[vk::binding(0,3)]] ConstantBuffer<OverlayUniforms> overlay;
