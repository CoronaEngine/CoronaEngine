// Fixed compute module. The per-material instruction stream and sampler
// descriptors are data. Only changes to this ABI invalidate its callers.
float4 graph_arithmetic(uint op, float4 a, float4 b, float4 t) {
    if (op == 2) return a * b;
    if (op == 3) return lerp(a, b, t.x);
    if (op == 4) return float4(pow(a.xyz, b.xxx), a.w);
    if (op == 5) return float4(normalize(lerp(float3(0,0,1), 2.f * a.xyz - 1.f, b.x)), 1.f);
    return a;
}

float4 graph_sample_uv(float2 inputUV, float4 u, float4 v, float2 extent) {
    float2 uv = float2(dot(u.xyz, float3(inputUV,1)), dot(v.xyz, float3(inputUV,1)));
    bool outside = any(uv < 0.f) || any(uv > 1.f);
    if (u.w == 2.f) uv = 1.f - abs(frac(uv * .5f) * 2.f - 1.f);
    float2 edge = .5f / extent;
    if (u.w != 0.f) uv = clamp(uv, edge, 1.f - edge);
    if (v.w != 0.f) uv = (floor(uv * extent) + .5f) / extent;
    return float4(uv, (u.w == 3.f && outside) ? 0.f : 1.f, 0.f);
}

float4 graph_sample_value(float4 texel, float scale, uint channel) {
    float4 value = texel * scale;
    if (channel < 4) return value[channel].xxxx;
    return value;
}

float2 graph_ggx(float roughness, float anisotropic) {
    float aspect = sqrt(1.f - anisotropic * .9f);
    float a = roughness * roughness;
    return max(.001f, float2(a / aspect, a * aspect));
}
