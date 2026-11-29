#include "follow_camera.slang"

[shader("vertex")]
float4 main(uint vertex : SV_VertexID, uint draw : SV_DrawIndex) : SV_Position {
    return mul(overlay.model, float4(*(float3*)pullVertex(vertex, draw), 1));
}
