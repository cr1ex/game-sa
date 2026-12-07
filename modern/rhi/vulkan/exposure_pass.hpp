// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "rhi/vulkan/pilot_renderer.hpp"
#include "rhi/vulkan/resources.hpp"

namespace game_sa::vulkan
{
class ExposurePass
{
public:
    explicit ExposurePass(VkDevice device) : device_(device) {}
    ExposurePass(const ExposurePass&) = delete;
    ExposurePass& operator=(const ExposurePass&) = delete;
    ~ExposurePass();

    void create(VkPhysicalDevice physical, const std::filesystem::path& shader_directory);
    void set_hdr_source(VkImageView view);
    void record(VkCommandBuffer command, RenderSize size, float elapsed_seconds, bool readback) const;
    VkBuffer result_buffer() const { return result_.handle; }
    ExposureMeasurement read() const;

private:
    VkDevice device_;
    Buffer result_{};
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet set_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline histogram_ = VK_NULL_HANDLE;
    VkPipeline reduce_ = VK_NULL_HANDLE;
};
}
