// SPDX-License-Identifier: GPL-3.0-or-later
struct FrameConstants
{
    float4 eyeAndNear;
    float4 rightAndInverseAspect;
    float4 upAndProjectionScale;
    float4 forward;
    float4 sunDirectionAndIntensity;
    float4 sunTransmission;
};

[[vk::push_constant]] ConstantBuffer<FrameConstants> frame;
