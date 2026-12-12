// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "render/scene.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <optional>
#include <string>

namespace game_sa
{
struct ExposureMeasurement
{
    std::array<std::uint32_t, GAME_SA_HDR_BINS> histogram{};
    double luminance_cd_m2{};
    double target_ev100{};
    double applied_ev100{pilot_exposure_ev100};
};

std::ostream& operator<<(std::ostream& stream, const ExposureMeasurement& measurement);

struct MeteringRegion
{
    std::uint32_t left;
    std::uint32_t top;
    std::uint32_t width;
    std::uint32_t height;
};

constexpr MeteringRegion metering_region(RenderSize size)
{
    const auto left = size.width / 4;
    const auto top = size.height / 4;
    return {left, top, size.width - 2 * left, size.height - 2 * top};
}

struct VulkanPreview
{
    std::string device;
    std::optional<ExposureMeasurement> exposure;
};

struct ReferenceIbl
{
    std::filesystem::path brdf_lut;
    float luminance_cd_m2 = 0;
};

VulkanPreview render_vulkan_preview(const Scene& scene, const FrameConstants& frame, RenderSize size,
    const std::filesystem::path& shader_directory, const std::filesystem::path& output, bool measure_exposure,
    bool sun_shadows = false, bool spot_shadows = false, const ReferenceIbl& reference_ibl = {});
std::string bake_vulkan_sky_cube(const FrameConstants& frame, const std::filesystem::path& shader_directory,
    const std::filesystem::path& output);
std::string prefilter_vulkan_sky_cube(const std::filesystem::path& input, const std::filesystem::path& shader_directory,
    const std::filesystem::path& output);
}
