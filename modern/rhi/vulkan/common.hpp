// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace game_sa::vulkan
{
template<typename T>
T structure(VkStructureType type)
{
    T result{};
    result.sType = type;
    return result;
}

inline void check(VkResult result, const char* operation)
{
    if (result != VK_SUCCESS)
        throw std::runtime_error(std::string(operation) + " failed (VkResult " + std::to_string(result) + ")");
}

inline VkImageMemoryBarrier2 image_transition(VkImage image, VkImageAspectFlags aspect,
    VkImageLayout old_layout, VkImageLayout new_layout, VkPipelineStageFlags2 source_stage,
    VkAccessFlags2 source_access, VkPipelineStageFlags2 dest_stage, VkAccessFlags2 dest_access)
{
    auto transition = structure<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
    transition.srcStageMask = source_stage;
    transition.srcAccessMask = source_access;
    transition.dstStageMask = dest_stage;
    transition.dstAccessMask = dest_access;
    transition.oldLayout = old_layout;
    transition.newLayout = new_layout;
    transition.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    transition.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    transition.image = image;
    transition.subresourceRange = {aspect, 0, 1, 0, 1};
    return transition;
}

inline VkShaderModule load_shader(VkDevice device, const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto position = input.tellg();
    if (position <= 0 || position > 4 * 1024 * 1024)
        throw std::runtime_error("Invalid or missing SPIR-V shader: " + path.string());
    const auto bytes = static_cast<std::size_t>(position);
    if (bytes % sizeof(std::uint32_t) != 0)
        throw std::runtime_error("Misaligned SPIR-V shader: " + path.string());

    std::vector<std::uint32_t> words(bytes / sizeof(std::uint32_t));
    if (!input.seekg(0) || !input.read(reinterpret_cast<char*>(words.data()), bytes) ||
        words.front() != 0x07230203)
        throw std::runtime_error("Invalid SPIR-V shader: " + path.string());

    auto info = structure<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    info.codeSize = bytes;
    info.pCode = words.data();
    VkShaderModule shader = VK_NULL_HANDLE;
    check(vkCreateShaderModule(device, &info, nullptr, &shader), "vkCreateShaderModule");
    return shader;
}

inline void set_render_area(VkCommandBuffer command, VkRect2D area)
{
    const VkViewport viewport{static_cast<float>(area.offset.x), static_cast<float>(area.offset.y),
        static_cast<float>(area.extent.width), static_cast<float>(area.extent.height), 0, 1};
    vkCmdSetViewport(command, 0, 1, &viewport);
    vkCmdSetScissor(command, 0, 1, &area);
}
}
