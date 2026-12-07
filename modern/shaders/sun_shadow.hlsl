// SPDX-License-Identifier: GPL-3.0-or-later
#include "sun_shadow.hlsli"

[[vk::push_constant]] ConstantBuffer<SunShadowProjection> projection;

float4 VSMain([[vk::location(0)]] float3 position : POSITION) : SV_Position
{
    return float4(projectSunShadow(position, projection), 1.0);
}
