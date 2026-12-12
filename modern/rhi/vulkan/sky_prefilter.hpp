// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "rhi/vulkan/resources.hpp"
#include "rhi/vulkan/sky_cube.hpp"

#include <array>
#include <cstdint>
#include <span>

namespace game_sa::vulkan
{
class SkyPrefilterPass
{
public:
    explicit SkyPrefilterPass(VkDevice device) : device_(device) {}
    SkyPrefilterPass(const SkyPrefilterPass&) = delete;
    SkyPrefilterPass& operator=(const SkyPrefilterPass&) = delete;
    ~SkyPrefilterPass();

    void create(VkPhysicalDevice physical, VkShaderModule vertex, VkShaderModule fragment,
        std::span<const std::uint16_t> base);
    void record(VkCommandBuffer command, const Buffer& readback) const;

private:
    void create_descriptors();

    VkDevice device_;
    Image cube_;
    Buffer staging_;
    std::array<std::array<VkImageView, sky_cube_layers>, sky_cube_levels - 1> faces_{};
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout descriptors_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet descriptors_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
};
}
