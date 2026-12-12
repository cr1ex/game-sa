// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "render/scene.hpp"

#include <vulkan/vulkan.h>

#include <array>
#include <bit>
#include <cstdint>

namespace game_sa::vulkan
{
// An odd extent puts each face's axis at the center of a texel.
inline constexpr VkExtent2D sky_cube_extent{65, 65};
inline constexpr auto sky_cube_format = VK_FORMAT_R16G16B16A16_SFLOAT;
inline constexpr std::uint32_t sky_cube_layers = 6;
inline constexpr std::uint32_t sky_cube_levels = std::bit_width(sky_cube_extent.width);

constexpr VkExtent2D sky_mip_extent(std::uint32_t level)
{
    return {sky_cube_extent.width >> level, sky_cube_extent.height >> level};
}

constexpr VkDeviceSize sky_mip_bytes(std::uint32_t level)
{
    const auto extent = sky_mip_extent(level);
    return static_cast<VkDeviceSize>(extent.width) * extent.height * sky_cube_layers * 4 * sizeof(std::uint16_t);
}

constexpr VkDeviceSize sky_mip_offset(std::uint32_t level)
{
    VkDeviceSize offset = 0;
    for (std::uint32_t mip = 0; mip < level; ++mip)
        offset += sky_mip_bytes(mip);
    return offset;
}

struct SkyCubeFace
{
    Vec3 forward;
    Vec3 right;
    Vec3 up;
};

inline constexpr std::array<SkyCubeFace, sky_cube_layers> sky_cube_faces{{
    {{1, 0, 0}, {0, 0, -1}, {0, 1, 0}},
    {{-1, 0, 0}, {0, 0, 1}, {0, 1, 0}},
    {{0, 1, 0}, {1, 0, 0}, {0, 0, -1}},
    {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}},
    {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}},
    {{0, 0, -1}, {-1, 0, 0}, {0, 1, 0}},
}};
}
