struct DrawPacket {
    uint vertexCount, instanceCount, firstVertex, firstInstance;
    uint geometryIndex, firstIndex;
    int baseVertex;
    uint parameterWord;
};
struct Geometry {
    uint* vertices;
    uint* indices;
    uint strideWords, indexBytes, vertexCount, reserved;
};
struct RasterRoot { DrawPacket* packets; Geometry* geometries; uint* parameters; uint groupBase; };
[[vk::push_constant]] ConstantBuffer<RasterRoot> drawRoot;

uint* pullVertex(uint corner, uint draw) {
    DrawPacket packet = drawRoot.packets[drawRoot.groupBase + draw];
    Geometry geometry = drawRoot.geometries[packet.geometryIndex];
    uint i = packet.firstIndex + corner;
    uint index = geometry.indexBytes == 2
        ? ((geometry.indices[i >> 1] >> ((i & 1) * 16)) & 65535)
        : geometry.indices[i];
    return geometry.vertices + (index + uint(packet.baseVertex)) * geometry.strideWords;
}
