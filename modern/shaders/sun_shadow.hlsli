// SPDX-License-Identifier: GPL-3.0-or-later
#include "../render/sun_shadow_constants.h"

struct SunShadowProjection
{
    float4 x;
    float4 y;
    float4 depth;
};

struct SunShadowCascades
{
    SunShadowProjection projections[GAME_SA_SUN_SHADOW_CASCADES];
    float4 viewDepths;
};

float3 projectSunShadow(float3 position, SunShadowProjection projection)
{
    float4 worldPoint = float4(position, 1.0);
    return float3(dot(projection.x, worldPoint), dot(projection.y, worldPoint), dot(projection.depth, worldPoint));
}
