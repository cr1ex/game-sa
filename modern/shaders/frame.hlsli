// SPDX-License-Identifier: GPL-3.0-or-later
struct FrameConstants
{
    float4 eyeAndNear;
    float4 rightAndInverseAspect;
    float4 upAndProjectionScale;
    float4 forward;
    float4 sunDirectionAndIntensity; // xyz direction, w pre-exposed illuminance before the atmosphere
    float4 sunTransmission;
    float4 pointLightPositionAndIntensity; // xyz meters, w pre-exposed candela
};

[[vk::push_constant]] ConstantBuffer<FrameConstants> frame;
