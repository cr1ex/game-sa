// SPDX-License-Identifier: GPL-3.0-or-later
struct SpotShadowProjection
{
    float4 positionAndNear;
    float4 right;
    float4 down;
    float4 forward;
};

float4 projectSpotShadow(float3 position, SpotShadowProjection projection)
{
    float3 relative = position - projection.positionAndNear.xyz;
    // Infinite-far reversed-Z projection. The clip depth is near / forward distance after division.
    return float4(dot(relative, projection.right.xyz), dot(relative, projection.down.xyz),
        projection.positionAndNear.w, dot(relative, projection.forward.xyz));
}
