// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "render/scene.hpp"

#include <filesystem>

namespace game_sa
{
void run_pilot_window(const Scene& scene, RenderSize size, double initial_hour, unsigned time_scale,
    const std::filesystem::path& shader_directory, bool measure_exposure, bool auto_exposure, bool sun_shadows,
    bool spot_shadows);
}
