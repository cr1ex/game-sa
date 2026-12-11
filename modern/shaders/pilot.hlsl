// SPDX-License-Identifier: GPL-3.0-or-later
#include "atmosphere.hlsli"
#include "spot_shadow.hlsli"
#include "sun_shadow.hlsli"
#include "../render/ggx_constants.h"

struct LocalLightUniform
{
    float4 positionAndIntensity;
    float4 colorAndOuterCosine;
    float4 directionAndInnerCosine;
    SpotShadowProjection shadowProjection;
};

[[vk::binding(0, 1)]] ConstantBuffer<LocalLightUniform> localLight;
[[vk::binding(5, 0)]] Texture2D<float2> brdfLut;
[[vk::binding(1, 1)]] Texture2D<float> spotShadowDepth;
[[vk::binding(0, 2)]] ConstantBuffer<SunShadowCascades> sunCascades;
[[vk::binding(1, 2)]] Texture2D<float> sunShadowDepth;

struct VertexInput
{
    [[vk::location(0)]] float3 position : POSITION;
    [[vk::location(1)]] float3 normal : NORMAL;
    [[vk::location(2)]] float3 baseColor : COLOR0;
    [[vk::location(3)]] float roughness : TEXCOORD0;
    [[vk::location(4)]] float metallic : TEXCOORD1;
    [[vk::location(5)]] float3 emissive : COLOR1;
};

struct Surface
{
    float4 clip : SV_Position;
    [[vk::location(0)]] float3 position : TEXCOORD0;
    [[vk::location(1)]] float3 normal : TEXCOORD1;
    [[vk::location(2)]] float3 baseColor : COLOR0;
    [[vk::location(3)]] float roughness : TEXCOORD2;
    [[vk::location(4)]] float metallic : TEXCOORD3;
    [[vk::location(5)]] float3 emissive : COLOR1;
};

Surface VSMain(VertexInput input)
{
    float3 relative = input.position - frame.eyeAndNear.xyz;
    float scale = frame.upAndProjectionScale.w;
    Surface output;
    output.clip = float4(
        dot(relative, frame.rightAndInverseAspect.xyz) * scale * frame.rightAndInverseAspect.w,
        -dot(relative, frame.upAndProjectionScale.xyz) * scale,
        frame.eyeAndNear.w,
        dot(relative, frame.forward.xyz)
    );
    output.position = input.position;
    output.normal = input.normal;
    output.baseColor = input.baseColor;
    output.roughness = input.roughness;
    output.metallic = input.metallic;
    output.emissive = input.emissive;
    return output;
}

float sampleShadowPcf(Texture2D<float> depth, float3 shadow, int2 origin, int size)
{
    if (any(abs(shadow.xy) >= 1) || shadow.z <= 0 || shadow.z >= 1)
        return 1;

    float2 location = (0.5 * shadow.xy + 0.5) * size - 0.5;
    int2 first = int2(floor(location));
    int2 limit = size - 1;
    float2 weight = frac(location);
    float2 rows;
    [unroll]
    for (int y = 0; y < 2; ++y)
    {
        float left = depth.Load(int3(origin + clamp(first + int2(0, y), 0, limit), 0));
        float right = depth.Load(int3(origin + clamp(first + int2(1, y), 0, limit), 0));
        rows[y] = lerp(shadow.z >= left ? 1.0 : 0.0, shadow.z >= right ? 1.0 : 0.0, weight.x);
    }
    return lerp(rows.x, rows.y, weight.y);
}

float sampleSunCascade(float3 position, uint cascade)
{
    float3 shadow = projectSunShadow(position, sunCascades.projections[cascade]);
    return sampleShadowPcf(sunShadowDepth, shadow, int2(cascade * GAME_SA_SUN_SHADOW_TILE_SIZE, 0),
        GAME_SA_SUN_SHADOW_TILE_SIZE);
}

float spotVisibility(float3 position)
{
    float4 clip = projectSpotShadow(position, localLight.shadowProjection);
    if (clip.w <= 0)
        return 1;
    uint width, height;
    spotShadowDepth.GetDimensions(width, height);
    return sampleShadowPcf(spotShadowDepth, clip.xyz / clip.w, int2(0, 0), int(width));
}

float sunVisibility(float3 position)
{
    float viewDepth = dot(position - frame.eyeAndNear.xyz, frame.forward.xyz);
    float4 range = sunCascades.viewDepths;
    if (viewDepth >= range.w)
        return 1.0;
    if (viewDepth <= range.x)
        return sampleSunCascade(position, 0);

    float distant = sampleSunCascade(position, 1);
    if (viewDepth < range.y)
        return lerp(sampleSunCascade(position, 0), distant, smoothstep(range.x, range.y, viewDepth));
    return lerp(distant, 1.0, smoothstep(range.z, range.w, viewDepth));
}

float3 directResponse(Surface surface, float3 n, float3 v, float3 l, float3 f0)
{
    float3 halfVector = v + l;
    float3 h = halfVector * rsqrt(max(dot(halfVector, halfVector), 1e-8));
    float noV = max(saturate(dot(n, v)), 1e-4);
    float noL = saturate(dot(n, l));
    float noH = saturate(dot(n, h));
    float voH = saturate(dot(v, h));

    float alpha = max(surface.roughness * surface.roughness, GAME_SA_GGX_MIN_ALPHA);
    float a2 = alpha * alpha;
    float denom = noH * noH * (a2 - 1) + 1;
    float distribution = a2 / (pi * denom * denom);
    float visibility = 0.5 / max(
        noL * sqrt(noV * noV * (1 - a2) + a2) +
        noV * sqrt(noL * noL * (1 - a2) + a2), 1e-6);
    float3 f = f0 + (1 - f0) * pow(1 - voH, 5);
    float3 diffuse = (1 - f) * (1 - surface.metallic) * surface.baseColor / pi;
    return (diffuse + distribution * visibility * f) * noL;
}

float4 shadeSurface(Surface surface, bool sunShadows, bool spotShadows)
{
    float3 n = normalize(surface.normal);
    float3 toCamera = frame.eyeAndNear.xyz - surface.position;
    float viewDistance = length(toCamera);
    float3 v = toCamera / max(viewDistance, 1e-6);
    float3 sun = frame.sunDirectionAndIntensity.xyz;
    float3 f0 = lerp(0.04, surface.baseColor, surface.metallic);
    float directVisibility = sunShadows && any(frame.sunTransmission.xyz > 0) ? sunVisibility(surface.position) : 1.0;
    float3 direct = directResponse(surface, n, v, sun, f0)
        * frame.sunDirectionAndIntensity.w * frame.sunTransmission.xyz * directVisibility;

    float3 ambient = diffuseSkyIrradiance(n) * (1 - f0) * (1 - surface.metallic) * surface.baseColor / pi;
    float height = observerHeight();
    float3 viewRay = -v;
    float mediumEnd = viewRay.y < horizonCosine(height)
        ? pathToGround(height, viewRay.y) : pathToTop(height, viewRay.y);
    LightAlongRay air = integrateAir(viewRay, sun, height, min(viewDistance * 0.001, mediumEnd), 3, true);
    float3 radiance = (direct + ambient + surface.emissive) * air.transmission +
        air.radiance * frame.sunDirectionAndIntensity.w;
    [branch]
    if (frame.referenceIblRadiance > 0)
    {
        float2 scaleBias = brdfLut.SampleLevel(atmosphereSampler, float2(saturate(dot(n, v)), surface.roughness), 0);
        float3 reflected = frame.referenceIblRadiance * (f0 * scaleBias.x + scaleBias.y);
        radiance = min(radiance + reflected * air.transmission, 65504.0);
    }
    [branch]
    if (localLight.positionAndIntensity.w > 0)
    {
        float3 toLight = localLight.positionAndIntensity.xyz - surface.position;
        float distanceSquared = dot(toLight, toLight);
        float3 l = toLight * rsqrt(max(distanceSquared, 1e-8));
        float cone = 1;
        if (localLight.colorAndOuterCosine.w >= 0)
            cone = smoothstep(localLight.colorAndOuterCosine.w, localLight.directionAndInnerCosine.w,
                dot(localLight.directionAndInnerCosine.xyz, -l));
        if (spotShadows && cone > 0)
            cone *= spotVisibility(surface.position);
        // The 10 cm emitter radius bounds the inverse-square term close to the source.
        float illuminance = localLight.positionAndIntensity.w * cone / max(distanceSquared, 0.01);
        float3 response = directResponse(surface, n, v, l, f0) * localLight.colorAndOuterCosine.rgb;
        radiance += (response * air.transmission) * illuminance;
        radiance = min(radiance, 65504.0); // Largest finite value in the RGBA16F target.
    }
    return float4(radiance, 1);
}

float4 PSMain(Surface surface) : SV_Target0
{
    return shadeSurface(surface, false, false);
}

float4 PSShadowed(Surface surface) : SV_Target0
{
    return shadeSurface(surface, true, false);
}

float4 PSSpotShadowed(Surface surface) : SV_Target0
{
    return shadeSurface(surface, false, true);
}

float4 PSSunAndSpotShadowed(Surface surface) : SV_Target0
{
    return shadeSurface(surface, true, true);
}
