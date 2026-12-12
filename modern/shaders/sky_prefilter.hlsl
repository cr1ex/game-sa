// SPDX-License-Identifier: GPL-3.0-or-later
#include "../render/ggx_constants.h"

struct FaceConstants
{
    float4 forwardAndRoughness;
    float4 right;
    float4 up;
};

[[vk::push_constant]] ConstantBuffer<FaceConstants> face;
[[vk::binding(0, 0)]] TextureCube<float4> sky;
[[vk::binding(1, 0)]] SamplerState skySampler;

float4 PSPrefilter([[vk::location(0)]] float2 ndc : TEXCOORD0) : SV_Target0
{
    float3 normal = normalize(face.forwardAndRoughness.xyz + ndc.x * face.right.xyz - ndc.y * face.up.xyz);
    float3 axis = abs(normal.z) < 0.999 ? float3(0, 0, 1) : float3(1, 0, 0);
    float3 tangent = normalize(cross(axis, normal));
    float3 bitangent = cross(normal, tangent);
    float roughness = face.forwardAndRoughness.w;
    float alpha = max(roughness * roughness, GAME_SA_GGX_MIN_ALPHA);
    float alphaSquared = alpha * alpha;
    float3 radiance = 0;
    float weight = 0;
    const uint sampleCount = 1024;

    // With N = V = R, GGX half-vector importance sampling leaves a normalized N·L weight.
    [loop]
    for (uint index = 0; index < sampleCount; ++index)
    {
        float u = (index + 0.5) / sampleCount;
        float cosThetaSquared = (1 - u) / (1 + (alphaSquared - 1) * u);
        float nDotL = 2 * cosThetaSquared - 1;
        if (nDotL > 0)
        {
            float azimuth = float(reversebits(index)) * (6.28318530718 / 4294967296.0);
            float cosine, sine;
            sincos(azimuth, sine, cosine);
            float lateral = 2 * sqrt(cosThetaSquared * saturate(1 - cosThetaSquared));
            float3 light = nDotL * normal + lateral * (cosine * tangent + sine * bitangent);
            radiance += nDotL * sky.SampleLevel(skySampler, light, 0).rgb;
            weight += nDotL;
        }
    }
    return float4(radiance / weight, 1);
}
