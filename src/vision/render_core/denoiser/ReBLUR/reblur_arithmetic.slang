// Keep the separate FP32 roundings of the REBLUR reference.
float reblur_round_mul(float a, float b) {
    precise float product = a * b;
    return product;
}
float reblur_round_add(float a, float b) {
    precise float sum = a + b;
    return sum;
}

float3 to_local(float3x3 basis, float3 ray) {
    return mul(basis, ray);
}

float3 reblur_reflect(float3 incident, float3 normal) {
    return reflect(incident, normal);
}
