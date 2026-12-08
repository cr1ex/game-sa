// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "render/scene.hpp"
#include "rhi/vulkan/resources.hpp"

#include <filesystem>
#include <optional>

namespace game_sa::vulkan
{
class SunShadowPass
{
public:
    explicit SunShadowPass(VkDevice device) : device_(device) {}
    SunShadowPass(const SunShadowPass&) = delete;
    SunShadowPass& operator=(const SunShadowPass&) = delete;
    ~SunShadowPass();

    void create(VkPhysicalDevice physical, VkFormat depth_format, const Scene& scene,
        const std::filesystem::path& shader_directory);
    void record(VkCommandBuffer command, VkBuffer vertices, VkBuffer indices, std::uint32_t index_count,
        const FrameConstants& frame);
    VkDescriptorSetLayout descriptor_layout() const { return set_layout_; }
    VkDescriptorSet descriptors() const { return descriptors_; }

private:
    VkDevice device_;
    SceneBounds bounds_{};
    std::optional<SunShadowCascades> cascades_;
    bool depth_ready_ = false;
    Image depth_;
    Buffer projection_buffer_;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet descriptors_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkShaderModule vertex_shader_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
};
}
