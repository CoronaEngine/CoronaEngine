// Test-only vertex input for the public indexed draw API shared by both SDKs.
// The engine fragment stage consumes the two original interpolants and DrawUniforms.
struct DrawUniforms { float2 scale; float2 translate; float4 clipRect; uint textureIndex; };
[[vk::binding(0,3)]] ConstantBuffer<DrawUniforms> draw;
struct Input {
    [[vk::location(0)]] float2 position : POSITION0;
    [[vk::location(1)]] float2 uv : TEXCOORD0;
    [[vk::location(2)]] float4 color : COLOR0;
};
struct Vertex { float4 position : SV_Position; float2 uv : TEXCOORD0; float4 color : COLOR0; };

[shader("vertex")]
Vertex main(Input v) {
    Vertex result;
    result.position = float4(v.position * draw.scale + draw.translate, 0, 1);
    result.uv = v.uv;
    result.color = v.color;
    return result;
}
