// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "render/scene.hpp"

#include <vulkan/vulkan.h>

#include <filesystem>
#include <optional>
#include <vector>

namespace game_sa::vulkan
{
std::optional<VkSurfaceFormatKHR> choose_present_format(VkPhysicalDevice physical, VkSurfaceKHR surface);

class Swapchain
{
public:
    Swapchain(VkDevice device, VkBuffer exposure) : device_(device), exposure_(exposure) {}
    Swapchain(const Swapchain&) = delete;
    Swapchain& operator=(const Swapchain&) = delete;
    ~Swapchain();

    bool recreate(VkPhysicalDevice physical, VkSurfaceKHR surface, RenderSize requested,
        std::uint32_t graphics_family, std::uint32_t present_family);
    VkExtent2D extent() const { return extent_; }
    void set_hdr_source(VkImageView view, const std::filesystem::path& shader_directory);
    VkResult acquire(VkSemaphore ready, std::uint32_t& index) const;
    VkSemaphore render_finished(std::uint32_t index) const { return images_[index].render_finished; }
    void record(VkCommandBuffer command, std::uint32_t index) const;
    VkResult present(VkQueue queue, std::uint32_t index) const;

private:
    void destroy_images();
    void create_tonemap_pipeline();

    struct Image
    {
        VkImage handle = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkSemaphore render_finished = VK_NULL_HANDLE;
    };

    VkDevice device_;
    VkBuffer exposure_;
    VkSwapchainKHR handle_ = VK_NULL_HANDLE;
    VkExtent2D extent_{};
    VkFormat format_ = VK_FORMAT_UNDEFINED;
    VkFormat pipeline_format_ = VK_FORMAT_UNDEFINED;
    std::vector<Image> images_;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet hdr_set_ = VK_NULL_HANDLE;
    VkPipelineLayout pipeline_layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkShaderModule vertex_shader_ = VK_NULL_HANDLE;
    VkShaderModule fragment_shader_ = VK_NULL_HANDLE;
};
}
