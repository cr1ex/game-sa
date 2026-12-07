// SPDX-License-Identifier: GPL-3.0-or-later
#include "exposure_result.hlsli"
#include "../render/exposure_adaptation.h"

[[vk::binding(0, 0)]] Texture2D<float4> hdrColor;

[[vk::binding(1, 0)]] RWStructuredBuffer<MeterResult> meterResult;

struct MeterSettings
{
    uint2 origin;
    uint2 extent;
    float inversePreExposure;
    float elapsedSeconds;
};

[[vk::push_constant]] ConstantBuffer<MeterSettings> settings;

groupshared uint localHistogram[GAME_SA_HDR_BINS];

[numthreads(GAME_SA_HDR_METER_GROUP_SIZE, GAME_SA_HDR_METER_GROUP_SIZE, 1)]
void CSHistogram(uint3 pixel : SV_DispatchThreadID, uint lane : SV_GroupIndex)
{
    localHistogram[lane] = 0;
    GroupMemoryBarrierWithGroupSync();
    if (all(pixel.xy < settings.extent))
    {
        float3 hdr = max(hdrColor.Load(int3(pixel.xy + settings.origin, 0)).rgb, 0.0);
        float luminance = dot(hdr, float3(GAME_SA_LUMA_RED, GAME_SA_LUMA_GREEN, GAME_SA_LUMA_BLUE))
            * settings.inversePreExposure;
        float logLuminance = log2(max(luminance, exp2(GAME_SA_HDR_MIN_LOG_LUMINANCE)));
        float bin = clamp((logLuminance - GAME_SA_HDR_MIN_LOG_LUMINANCE) / GAME_SA_HDR_BIN_WIDTH,
            0.0, GAME_SA_HDR_BINS - 1.0);
        InterlockedAdd(localHistogram[(uint)(isnan(bin) ? 0.0 : bin)], 1);
    }
    GroupMemoryBarrierWithGroupSync();
    if (localHistogram[lane] != 0)
        InterlockedAdd(meterResult[0].histogram[lane], localHistogram[lane]);
}

[numthreads(1, 1, 1)]
void CSReduce()
{
    uint samples = settings.extent.x * settings.extent.y;
    uint trim = samples / GAME_SA_HDR_TAIL_DIVISOR;
    uint last = samples - trim;
    uint cumulative = 0;
    float sum = 0;
    for (uint bin = 0; bin < GAME_SA_HDR_BINS; ++bin)
    {
        uint begin = clamp(cumulative, trim, last);
        cumulative += meterResult[0].histogram[bin];
        uint end = clamp(cumulative, trim, last);
        sum += (end - begin) * (GAME_SA_HDR_MIN_LOG_LUMINANCE + (bin + 0.5) * GAME_SA_HDR_BIN_WIDTH);
    }
    float logLuminance = sum / (samples - 2 * trim);
    meterResult[0].luminance = exp2(logLuminance);
    float target = clamp(logLuminance + GAME_SA_HDR_EV100_OFFSET, GAME_SA_HDR_MIN_EV100, GAME_SA_HDR_MAX_EV100);
    meterResult[0].ev100 = target;
    meterResult[0].appliedEv100 = adapt_exposure(meterResult[0].appliedEv100, target, settings.elapsedSeconds);
}
