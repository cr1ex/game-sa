// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "render/scene.hpp"
#include "rhi/vulkan/resources.hpp"

#include <filesystem>

namespace game_sa::vulkan
{
class SpotShadowPass
{
public:
    explicit SpotShadowPass(VkDevice device) : device_(device) {}
    SpotShadowPass(const SpotShadowPass&) = delete;
    SpotShadowPass& operator=(const SpotShadowPass&) = delete;
    ~SpotShadowPass();

    void create(VkPhysicalDevice physical, VkFormat depth_format, const PointLight& light,
        const std::filesystem::path& shader_directory);
    void record(VkCommandBuffer command, VkBuffer vertices, VkBuffer indices, std::uint32_t index_count) const;
    const SpotShadowProjection& projection() const { return projection_; }
    VkImageView depth_view() const { return depth_.view; }

private:
    VkDevice device_;
    SpotShadowProjection projection_{};
    Image depth_;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkShaderModule vertex_shader_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
};
}
