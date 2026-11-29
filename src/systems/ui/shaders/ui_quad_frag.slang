struct DrawUniforms { float2 scale; float2 translate; float4 clipRect; uint textureIndex; };
[[vk::binding(0,3)]] ConstantBuffer<DrawUniforms> draw;
struct Vertex { float4 position : SV_Position; float2 uv : TEXCOORD0; float4 color : COLOR0; };
[[vk::binding(0,0)]] Sampler2D<float4> textures[];
[shader("fragment")]
void main(Vertex v, out float4 outColor : SV_Target0) {
    if (any(v.position.xy < draw.clipRect.xy) || any(v.position.xy >= draw.clipRect.zw)) discard;
    outColor = float4(pow(v.color.rgb, 2.2), v.color.a) * textures[draw.textureIndex].Sample(v.uv);
}
