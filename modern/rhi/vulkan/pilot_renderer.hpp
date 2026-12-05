// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "render/scene.hpp"

#include <filesystem>
#include <string>

namespace game_sa
{
std::string render_vulkan_preview(const Scene& scene, const FrameConstants& frame, RenderSize size,
    const std::filesystem::path& shader_directory, const std::filesystem::path& output);
}
