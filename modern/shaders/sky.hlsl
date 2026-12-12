// SPDX-License-Identifier: GPL-3.0-or-later
#include "atmosphere.hlsli"

struct ScreenVertex
{
    float4 position : SV_Position;
    [[vk::location(0)]] float2 ndc : TEXCOORD0;
};

ScreenVertex VSMain(uint id : SV_VertexID)
{
    float2 corner = float2((id << 1) & 2, id & 2);
    ScreenVertex result;
    result.ndc = corner * 2 - 1;
    result.position = float4(result.ndc, 0, 1);
    return result;
}

float3 integrateSky(float3 ray, float3 sun, float height, bool hitsGround)
{
    float distance = hitsGround ? pathToGround(height, ray.y) : pathToTop(height, ray.y);
    LightAlongRay air = integrateAir(ray, sun, height, distance, 32, true);
    if (hitsGround)
    {
        air.radiance += air.transmission * reflectedGroundRadiance(ray, sun, height, distance, true);
    }
    else
    {
        // A faint sky background precedes the star and moon passes.
        air.radiance += air.transmission * float3(0.00006, 0.00009, 0.00016);
    }
    return air.radiance;
}

float4 PSMultipleScatter(ScreenVertex pixel) : SV_Target0
{
    float2 uv = floor((pixel.ndc + 1) * 0.5 * GAME_SA_MULTI_SCATTER_SIZE) / (GAME_SA_MULTI_SCATTER_SIZE - 1);
    float height = atmosphereHeight * uv.y * uv.y;
    float signedUp = uv.x * 2 - 1;
    float sunUp = signedUp * abs(signedUp);
    float3 sun = float3(sqrt(saturate(1 - sunUp * sunUp)), sunUp, 0);
    float horizon = horizonCosine(height);
    float3 source = 0;
    float3 response = 0;
    const uint rings = 8;
    const uint sectors = 8;
    [loop]
    for (uint ring = 0; ring < rings; ++ring)
    {
        float y = (ring + 0.5) * (2.0 / rings) - 1;
        float horizontal = sqrt(saturate(1 - y * y));
        bool hitsGround = y < horizon;
        float distance = hitsGround ? pathToGround(height, y) : pathToTop(height, y);
        [loop]
        for (uint sector = 0; sector < sectors; ++sector)
        {
            float azimuth = (sector + 0.25 + 0.5 * (ring % 2)) * (2 * pi / sectors);
            float3 ray = float3(horizontal * cos(azimuth), y, horizontal * sin(azimuth));
            LightAlongRay air = integrateAir(ray, sun, height, distance, 16, false);
            if (hitsGround)
            {
                air.radiance += air.transmission * reflectedGroundRadiance(ray, sun, height, distance, false);
                air.scatteringResponse += air.transmission * groundAlbedo;
            }
            source += air.radiance;
            response += air.scatteringResponse;
        }
    }

    // The local isotropic solution sums successive orders as a geometric series.
    const float samples = rings * sectors;
    return float4((source / samples) / max(1 - response / samples, 0.05), 1);
}

float4 PSSkyView(ScreenVertex pixel) : SV_Target0
{
    float2 texel = floor((pixel.ndc + 1) * 0.5 * float2(GAME_SA_SKY_VIEW_WIDTH, GAME_SA_SKY_VIEW_HEIGHT));
    bool hitsGround = texel.y >= skyHalfRows;
    float row = texel.y - (hitsGround ? skyHalfRows : 0);
    float t = row / (skyHalfRows - 1);
    float height = observerHeight();
    float horizon = asin(horizonCosine(height));
    float endElevation = hitsGround ? -pi * 0.5 : pi * 0.5;
    float elevation = lerp(horizon, endElevation, t * t);
    float azimuth = texel.x / (GAME_SA_SKY_VIEW_WIDTH - 1) * pi;
    float3 ray = float3(cos(azimuth) * cos(elevation), sin(elevation), sin(azimuth) * cos(elevation));
    float sunUp = frame.sunDirectionAndIntensity.y;
    float3 sun = float3(sqrt(saturate(1 - sunUp * sunUp)), sunUp, 0);
    return float4(integrateSky(ray, sun, height, hitsGround), 1);
}

float4 PSIrradiance(ScreenVertex pixel) : SV_Target0
{
    uint coefficient = uint((pixel.ndc.x + 1) * 0.5 * GAME_SA_SKY_SH_COEFFICIENTS);
    const uint rings = 16;
    const uint sectors = 16;
    float horizonUp = horizonCosine(observerHeight());
    float horizon = asin(horizonUp);
    float3 projected = 0;
    [loop]
    for (uint ring = 0; ring < rings; ++ring)
    {
        float t = (ring + 0.5) * (2.0 / rings) - 1;
        float hemisphere = t < 0 ? 1 + horizonUp : 1 - horizonUp;
        float y = horizonUp + sign(t) * t * t * hemisphere;
        float horizontal = sqrt(saturate(1 - y * y));
        float weight = 2 * abs(t) * hemisphere * (4 * pi / (rings * sectors));
        [loop]
        for (uint sector = 0; sector < sectors; ++sector)
        {
            float azimuth = (sector + 0.25 + 0.5 * (ring % 2)) * (2 * pi / sectors);
            float3 ray = float3(horizontal * cos(azimuth), y, horizontal * sin(azimuth));
            projected += sampleSkyView(ray, horizon) * shBasis(coefficient, ray) * weight;
        }
    }
    float cosineConvolution = coefficient == 0 ? pi : (coefficient < 4 ? 2 * pi / 3 : pi / 4);
    return float4(projected * cosineConvolution, 1);
}

float3 skyRay(float2 ndc)
{
    float2 slope = ndc / frame.upAndProjectionScale.w;
    return normalize(frame.forward.xyz + frame.rightAndInverseAspect.xyz *
        (slope.x / frame.rightAndInverseAspect.w) - frame.upAndProjectionScale.xyz * slope.y);
}

float4 PSCube(ScreenVertex pixel) : SV_Target0
{
    float3 ray = sunLocalDirection(skyRay(pixel.ndc));
    float3 radiance = sampleSkyView(ray, asin(horizonCosine(observerHeight())));
    return float4(radiance * frame.sunDirectionAndIntensity.w, 1);
}

float4 PSBackground(ScreenVertex pixel) : SV_Target0
{
    float3 worldRay = skyRay(pixel.ndc);
    float height = observerHeight();
    float horizon = horizonCosine(height);
    float3 radiance = sampleSkyView(sunLocalDirection(worldRay), asin(horizon));

    float chord = length(worldRay - frame.sunDirectionAndIntensity.xyz);
    const float angularRadius = GAME_SA_SOLAR_ANGULAR_RADIUS_DEGREES * pi / 180;
    float edgeWidth = clamp(fwidth(chord), 1e-6, angularRadius);
    float disc = 1 - smoothstep(angularRadius - edgeWidth * 0.5, angularRadius + edgeWidth * 0.5, chord);
    float horizonWidth = max(fwidth(worldRay.y), 1e-6);
    float visible = smoothstep(horizon - horizonWidth * 0.5, horizon + horizonWidth * 0.5, worldRay.y);
    // Divide the solar irradiance by the projected disc solid angle to recover its radiance.
    radiance += disc * visible * sunTransmission(height, max(horizon, worldRay.y)) / (pi * angularRadius * angularRadius);
    return float4(radiance * frame.sunDirectionAndIntensity.w, 1);
}
