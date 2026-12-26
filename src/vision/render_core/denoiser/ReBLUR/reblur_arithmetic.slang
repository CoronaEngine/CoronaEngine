// Keep the separate FP32 roundings of the REBLUR reference.
float reblur_round_mul(float a, float b) {
    precise float product = a * b;
    return product;
}

float3 reblur_reflect(float3 incident, float3 normal) {
    return reflect(incident, normal);
}
