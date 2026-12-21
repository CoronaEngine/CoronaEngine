#include "../../../systems/common/raster_geometry.slang"
struct DrawUniforms { float2 scale; float2 translate; float4 clipRect; uint textureIndex; };
[[vk::binding(0,3)]] ConstantBuffer<DrawUniforms> draw;
struct Vertex { float4 position : SV_Position; float2 uv : TEXCOORD0; float4 color : COLOR0; };

[shader("vertex")]
Vertex main(uint vertex : SV_VertexID, uint drawID : SV_DrawIndex) {
    uint* data = pullVertex(vertex, drawID);
    Vertex v;
    v.position = float4(*(float2*)data * draw.scale + draw.translate, 0, 1);
    v.uv = *(float2*)(data + 2);
    v.color = *(float4*)(data + 4);
    return v;
}
