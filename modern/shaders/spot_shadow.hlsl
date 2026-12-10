// SPDX-License-Identifier: GPL-3.0-or-later
#include "spot_shadow.hlsli"

[[vk::push_constant]] ConstantBuffer<SpotShadowProjection> projection;

float4 VSMain([[vk::location(0)]] float3 position : POSITION) : SV_Position
{
    return projectSpotShadow(position, projection);
}
