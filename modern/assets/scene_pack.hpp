// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "render/scene.hpp"

#include <filesystem>

namespace game_sa
{
Scene load_scene_pack(const std::filesystem::path& path);
}
