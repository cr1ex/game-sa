// SPDX-License-Identifier: GPL-3.0-or-later
struct PointLightConstants
{
    float4 positionAndIntensity; // xyz meters, w pre-exposed candela
    float4 color;
};

struct FrameConstants
{
    float4 eyeAndNear;
    float4 rightAndInverseAspect;
    float4 upAndProjectionScale;
    float4 forward;
    float4 sunDirectionAndIntensity; // xyz direction, w pre-exposed illuminance before the atmosphere
    float4 sunTransmission;
    PointLightConstants pointLight;
};

[[vk::push_constant]] ConstantBuffer<FrameConstants> frame;
