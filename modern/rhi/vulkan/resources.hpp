// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <vulkan/vulkan.h>

namespace game_sa::vulkan
{
struct Buffer
{
    VkBuffer handle = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
};

struct Image
{
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
};

void create_host_buffer(VkPhysicalDevice physical, VkDevice device, Buffer& buffer,
    VkDeviceSize bytes, VkBufferUsageFlags usage);
void upload_bytes(VkDevice device, const Buffer& buffer, const void* data, VkDeviceSize bytes);
void destroy_buffer(VkDevice device, Buffer& buffer);

void create_image(VkPhysicalDevice physical, VkDevice device, Image& image, VkExtent2D extent,
    VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect);
void destroy_image(VkDevice device, Image& image);
void record_sampled_color_upload(VkCommandBuffer command, const Buffer& staging, const Image& image, VkExtent2D extent);

inline constexpr auto shadow_read_layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
void begin_shadow_depth(VkCommandBuffer command, const Image& depth, VkExtent2D extent, bool previously_sampled);
void end_shadow_depth(VkCommandBuffer command, const Image& depth);

VkPipeline create_fullscreen_pipeline(VkDevice device, VkShaderModule vertex, VkShaderModule fragment,
    const char* fragment_entry, VkPipelineLayout layout, VkFormat color, VkFormat depth = VK_FORMAT_UNDEFINED);

VkPipeline create_mesh_pipeline(VkDevice device, VkShaderModule vertex, VkShaderModule fragment,
    const char* fragment_entry, VkPipelineLayout layout, VkFormat color, VkFormat depth);
}
