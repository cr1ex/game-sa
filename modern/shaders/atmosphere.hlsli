// SPDX-License-Identifier: GPL-3.0-or-later
#include "frame.hlsli"
#include "../environment/atmosphere_constants.h"

[[vk::binding(0, 0)]] Texture2D<float4> transmittanceLut;
[[vk::binding(1, 0)]] SamplerState atmosphereSampler;
[[vk::binding(2, 0)]] Texture2D<float4> skyViewLut;
[[vk::binding(3, 0)]] Texture2D<float4> skyIrradianceLut;
[[vk::binding(4, 0)]] Texture2D<float4> multiScatterLut;

static const float pi = 3.14159265359;
static const float earthRadius = GAME_SA_ATMOSPHERE_GROUND_RADIUS * 0.001;
static const float atmosphereHeight = GAME_SA_ATMOSPHERE_HEIGHT * 0.001;
static const float topRadius = earthRadius + atmosphereHeight;
static const float topTangent = sqrt(atmosphereHeight * (earthRadius + topRadius));
static const float3 rayleigh = float3(GAME_SA_RAYLEIGH_EXTINCTION) * 1000;
static const float mieScattering = GAME_SA_MIE_SCATTERING * 1000;
static const float mieExtinction = GAME_SA_MIE_EXTINCTION * 1000;
static const float3 ozoneAbsorption = float3(GAME_SA_OZONE_ABSORPTION) * 1000;
static const float rayleighScale = GAME_SA_RAYLEIGH_SCALE_HEIGHT * 0.001;
static const float mieScale = GAME_SA_MIE_SCALE_HEIGHT * 0.001;
static const float ozonePeak = GAME_SA_OZONE_PEAK_HEIGHT * 0.001;
static const float ozoneHalfWidth = GAME_SA_OZONE_HALF_WIDTH * 0.001;
static const float3 groundAlbedo = float3(0.055, 0.069, 0.067);
static const float skyHalfRows = GAME_SA_SKY_VIEW_HEIGHT / 2;

float observerHeight()
{
    return clamp(frame.eyeAndNear.y * 0.001, 0.0, atmosphereHeight);
}

float tangentSquared(float height)
{
    return height * (2 * earthRadius + height);
}

float horizonCosine(float height)
{
    return -sqrt(tangentSquared(height)) / (earthRadius + height);
}

float pathToTop(float height, float upCosine)
{
    float radius = earthRadius + height;
    float radial = radius * upCosine;
    float difference = (atmosphereHeight - height) * (topRadius + radius);
    float root = sqrt(radial * radial + difference);
    return radial > 0 ? difference / (root + radial) : root - radial;
}

float pathToGround(float height, float upCosine)
{
    float radial = -(earthRadius + height) * upCosine;
    float tangent2 = tangentSquared(height);
    float denominator = radial + sqrt(max(radial * radial - tangent2, 0.0));
    return tangent2 / max(denominator, 1e-6);
}

float3 sunTransmission(float height, float upCosine)
{
    float tangent = sqrt(tangentSquared(height));
    if (upCosine < -tangent / (earthRadius + height))
        return 0;
    float shortest = atmosphereHeight - height;
    float longest = tangent + topTangent;
    float2 uv = saturate(float2((pathToTop(height, upCosine) - shortest) / (longest - shortest),
        tangent / topTangent));
    uint width;
    uint heightTexels;
    transmittanceLut.GetDimensions(width, heightTexels);
    float2 dimensions = float2(width, heightTexels);
    return transmittanceLut.SampleLevel(atmosphereSampler, (uv * (dimensions - 1) + 0.5) / dimensions, 0).rgb;
}

float altitudeAlongRay(float height, float upCosine, float distance)
{
    // Keep the small difference from the Earth surface in kilometers, without subtracting large radii.
    float offset2 = max(tangentSquared(height) + distance *
        (distance + 2 * (earthRadius + height) * upCosine), 0.0);
    return offset2 / (sqrt(earthRadius * earthRadius + offset2) + earthRadius);
}

float3 multiScatterRadiance(float height, float sunUp)
{
    float2 uv = float2(0.5 + 0.5 * sign(sunUp) * sqrt(abs(sunUp)), sqrt(saturate(height / atmosphereHeight)));
    float2 texel = uv * (GAME_SA_MULTI_SCATTER_SIZE - 1);
    return multiScatterLut.SampleLevel(atmosphereSampler, (texel + 0.5) / GAME_SA_MULTI_SCATTER_SIZE, 0).rgb;
}

float3 reflectedGroundRadiance(float3 ray, float3 sun, float height, float distance, bool includeMultiple)
{
    float3 origin = float3(0, earthRadius + height, 0);
    float groundSunUp = dot(origin + ray * distance, sun) / earthRadius;
    float3 incident = max(groundSunUp, 0) * sunTransmission(0, groundSunUp) / pi;
    if (includeMultiple)
        incident += multiScatterRadiance(0, clamp(groundSunUp, -1.0, 1.0));
    return groundAlbedo * incident;
}

struct LightAlongRay
{
    float3 radiance;
    float3 transmission;
    float3 scatteringResponse;
};

LightAlongRay integrateAir(float3 ray, float3 sun, float height, float distance, uint steps, bool includeMultiple)
{
    float cosine = clamp(dot(ray, sun), -1.0, 1.0);
    float rayleighPhase = (3.0 / (16 * pi)) * (1 + cosine * cosine);
    const float g = 0.8;
    float miePhase = (3 * (1 - g * g) / (8 * pi * (2 + g * g))) * (1 + cosine * cosine)
        / pow(1 + g * g - 2 * g * cosine, 1.5);

    float3 origin = float3(0, earthRadius + height, 0);
    LightAlongRay result;
    result.transmission = 1;
    result.radiance = 0;
    result.scatteringResponse = 0;
    float previousDistance = 0;
    [loop]
    for (uint i = 0; i < steps; ++i)
    {
        float fraction = (i + 1.0) / steps;
        float endDistance = fraction * fraction * distance;
        float stepLength = endDistance - previousDistance;
        float sampleDistance = (endDistance + previousDistance) * 0.5;
        previousDistance = endDistance;

        float altitude = min(altitudeAlongRay(height, ray.y, sampleDistance), atmosphereHeight);
        float3 position = origin + ray * sampleDistance;
        float sunUp = clamp(dot(position, sun) / (earthRadius + altitude), -1.0, 1.0);
        float airDensity = exp(-altitude / rayleighScale);
        float aerosolDensity = exp(-altitude / mieScale);
        float ozoneDensity = saturate(1 - abs(altitude - ozonePeak) / ozoneHalfWidth);
        float3 extinction = rayleigh * airDensity + mieExtinction * aerosolDensity + ozoneAbsorption * ozoneDensity;
        float3 scattered = rayleighPhase * rayleigh * airDensity + miePhase * mieScattering * aerosolDensity;
        float3 scatterCoefficient = rayleigh * airDensity + mieScattering * aerosolDensity;

        float3 opticalDepth = extinction * stepLength;
        float3 segmentTransmission = exp(-opticalDepth);
        float3 meanTransmission = select(opticalDepth > 1e-3,
            (1 - segmentTransmission) / max(opticalDepth, 1e-6), 1 - 0.5 * opticalDepth);
        float3 segmentWeight = result.transmission * meanTransmission * stepLength;
        float3 incident = scattered * sunTransmission(altitude, sunUp);
        if (includeMultiple)
            incident += scatterCoefficient * multiScatterRadiance(altitude, sunUp);
        else
            result.scatteringResponse += segmentWeight * scatterCoefficient;
        result.radiance += segmentWeight * incident;
        result.transmission *= segmentTransmission;
    }
    return result;
}

float3 sunLocalDirection(float3 worldDirection)
{
    float2 horizontalSun = frame.sunDirectionAndIntensity.xz;
    float length2 = dot(horizontalSun, horizontalSun);
    float2 localX = length2 > 1e-8 ? horizontalSun * rsqrt(length2) : float2(1, 0);
    float2 localZ = float2(-localX.y, localX.x);
    return float3(dot(worldDirection.xz, localX), worldDirection.y, dot(worldDirection.xz, localZ));
}

float3 sampleSkyView(float3 ray, float horizon)
{
    float elevation = asin(clamp(ray.y, -1.0, 1.0));
    float horizontal = length(ray.xz);
    float azimuth = horizontal > 1e-6 ? acos(clamp(ray.x / horizontal, -1.0, 1.0)) : 0;
    bool above = elevation >= horizon;
    float angularRange = above ? pi * 0.5 - horizon : pi * 0.5 + horizon;
    float vertical = sqrt(saturate(abs(elevation - horizon) / angularRange));
    float2 texel = float2(azimuth / pi * (GAME_SA_SKY_VIEW_WIDTH - 1),
        vertical * (skyHalfRows - 1) + (above ? 0 : skyHalfRows));
    return skyViewLut.SampleLevel(atmosphereSampler,
        (texel + 0.5) / float2(GAME_SA_SKY_VIEW_WIDTH, GAME_SA_SKY_VIEW_HEIGHT), 0).rgb;
}

float shBasis(uint index, float3 direction)
{
    const float x = direction.x;
    const float y = direction.y;
    const float z = direction.z;
    switch (index)
    {
        case 0: return 0.282095;
        case 1: return 0.488603 * x;
        case 2: return 0.488603 * y;
        case 3: return 0.488603 * z;
        case 4: return 1.092548 * x * z;
        case 5: return 1.092548 * y * z;
        case 6: return 0.315392 * (3 * y * y - 1);
        case 7: return 1.092548 * x * y;
        default: return 0.546274 * (x * x - z * z);
    }
}

float3 diffuseSkyIrradiance(float3 worldNormal)
{
    float3 localNormal = sunLocalDirection(worldNormal);
    float3 irradiance = 0;
    [unroll]
    for (uint i = 0; i < GAME_SA_SKY_SH_COEFFICIENTS; ++i)
        irradiance += skyIrradianceLut.Load(int3(i, 0, 0)).rgb * shBasis(i, localNormal);
    return max(irradiance, 0) * frame.sunDirectionAndIntensity.w;
}
