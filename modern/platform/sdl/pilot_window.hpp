// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "render/scene.hpp"

#include <filesystem>

namespace game_sa
{
void run_pilot_window(const Scene& scene, RenderSize size, unsigned initial_hour,
    const std::filesystem::path& shader_directory);
}
