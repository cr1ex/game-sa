// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "render/scene.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace game_sa
{
struct ExposureMeasurement
{
    std::array<std::uint32_t, 64> histogram{};
    double luminance_cd_m2{};
    double target_ev100{};
};

struct VulkanPreview
{
    std::string device;
    std::optional<ExposureMeasurement> exposure;
};

VulkanPreview render_vulkan_preview(const Scene& scene, const FrameConstants& frame, RenderSize size,
    const std::filesystem::path& shader_directory, const std::filesystem::path& output, bool measure_exposure);
}
