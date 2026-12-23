#include "follow_camera.slang"

[shader("vertex")]
float4 main(uint corner : SV_VulkanVertexID,
            out nointerpolation uint triangle : TEXCOORD0) : SV_Position {
    triangle = corner / 3;
    return mul(overlay.model, float4(positionAt(vertexWord(corner)), 1));
}
