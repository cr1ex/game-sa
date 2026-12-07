// SPDX-License-Identifier: GPL-3.0-or-later
#include "exposure_result.hlsli"

[[vk::binding(0, 0)]] Texture2D<float4> hdrColor;
[[vk::binding(1, 0)]] StructuredBuffer<MeterResult> meterResult;

struct OutputSettings
{
    uint encodeSrgb;
};

[[vk::push_constant]] ConstantBuffer<OutputSettings> settings;

float4 VSMain(uint id : SV_VertexID) : SV_Position
{
    float2 corner = float2((id << 1) & 2, id & 2);
    return float4(corner * 2 - 1, 0, 1);
}

float3 linearToSrgb(float3 color)
{
    return select(color <= 0.0031308, 12.92 * color, 1.055 * pow(color, 1.0 / 2.4) - 0.055);
}

float4 toneMap(float4 pixel, float exposureScale)
{
    float3 hdr = max(hdrColor.Load(int3(int2(pixel.xy), 0)).rgb, 0) * exposureScale;
    float3 mapped = hdr / (1 + hdr);
    return float4(settings.encodeSrgb != 0 ? linearToSrgb(mapped) : mapped, 1);
}

float4 PSMain(float4 pixel : SV_Position) : SV_Target0
{
    return toneMap(pixel, 1.0);
}

float4 PSAuto(float4 pixel : SV_Position) : SV_Target0
{
    return toneMap(pixel, exp2(GAME_SA_REFERENCE_EV100 - meterResult[0].appliedEv100));
}
