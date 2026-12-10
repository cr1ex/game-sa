// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "rhi/vulkan/pilot_renderer.hpp"

#include <vulkan/vulkan.h>

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>

namespace game_sa
{
struct VulkanWindowFrame
{
    bool presented = false;
    std::optional<ExposureMeasurement> exposure;
};

class VulkanWindowRenderer
{
public:
    using CreateSurface = std::function<VkSurfaceKHR(VkInstance)>;

    VulkanWindowRenderer(const Scene& scene, const std::filesystem::path& shader_directory,
        std::span<const char* const> instance_extensions, const CreateSurface& create_surface,
        bool measure_exposure, bool auto_exposure, bool sun_shadows, bool spot_shadows);
    ~VulkanWindowRenderer();

    VulkanWindowFrame draw(const Camera& camera, RenderSize requested_size, double solar_hour,
        std::chrono::nanoseconds visible_time);
    std::string device_name() const;
    std::uint32_t swapchain_generation() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
