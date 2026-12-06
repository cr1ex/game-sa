// SPDX-License-Identifier: GPL-3.0-or-later
#include "atmosphere.hlsli"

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

float4 PSMain(Surface surface) : SV_Target0
{
    float3 n = normalize(surface.normal);
    float3 toCamera = frame.eyeAndNear.xyz - surface.position;
    float viewDistance = length(toCamera);
    float3 v = toCamera / max(viewDistance, 1e-6);
    float3 l = frame.sunDirectionAndIntensity.xyz;
    float3 halfVector = v + l;
    float3 h = halfVector * rsqrt(max(dot(halfVector, halfVector), 1e-8));
    float noV = max(saturate(dot(n, v)), 1e-4);
    float noL = saturate(dot(n, l));
    float noH = saturate(dot(n, h));
    float voH = saturate(dot(v, h));

    float alpha = max(surface.roughness * surface.roughness, 0.0025);
    float a2 = alpha * alpha;
    float denom = noH * noH * (a2 - 1) + 1;
    float distribution = a2 / (pi * denom * denom);
    float visibility = 0.5 / max(
        noL * sqrt(noV * noV * (1 - a2) + a2) +
        noV * sqrt(noL * noL * (1 - a2) + a2), 1e-6);
    float3 f0 = lerp(0.04, surface.baseColor, surface.metallic);
    float3 f = f0 + (1 - f0) * pow(1 - voH, 5);
    float3 diffuse = (1 - f) * (1 - surface.metallic) * surface.baseColor / pi;
    float3 direct = (diffuse + distribution * visibility * f)
        * noL * frame.sunDirectionAndIntensity.w * frame.sunTransmission.xyz;

    float3 ambient = diffuseSkyIrradiance(n) * (1 - f0) * (1 - surface.metallic) * surface.baseColor / pi;
    float height = observerHeight();
    float3 viewRay = -v;
    float mediumEnd = viewRay.y < horizonCosine(height)
        ? pathToGround(height, viewRay.y) : pathToTop(height, viewRay.y);
    LightAlongRay air = integrateAir(viewRay, l, height, min(viewDistance * 0.001, mediumEnd), 3, true);
    float3 radiance = (direct + ambient + surface.emissive) * air.transmission +
        air.radiance * frame.sunDirectionAndIntensity.w;
    return float4(radiance, 1);
}
