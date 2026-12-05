// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "render/scene.hpp"

#include <vulkan/vulkan.h>

#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>

namespace game_sa
{
class VulkanWindowRenderer
{
public:
    using CreateSurface = std::function<VkSurfaceKHR(VkInstance)>;

    VulkanWindowRenderer(const Scene& scene, const std::filesystem::path& shader_directory,
        std::span<const char* const> instance_extensions, const CreateSurface& create_surface);
    ~VulkanWindowRenderer();

    bool draw(const Camera& camera, RenderSize requested_size, double solar_hour);
    std::string device_name() const;
    std::uint32_t swapchain_generation() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
