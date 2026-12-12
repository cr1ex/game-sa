// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <system_error>

namespace game_sa
{
inline bool write_binary_atomic(const std::filesystem::path& path, std::span<const std::byte> bytes)
{
    // Stage on the same filesystem so a failed write leaves the previous output intact.
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto staging = path.parent_path() / (".game-sa-bake-" + std::to_string(nonce));
    std::error_code error;
    if (!std::filesystem::create_directory(staging, error))
        return false;

    const auto temporary = staging / "output";
    std::ofstream output(temporary, std::ios::binary);
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    output.close();
    if (output)
        std::filesystem::rename(temporary, path, error);
    const bool written = output && !error;

    std::error_code cleanup_error;
    std::filesystem::remove(temporary, cleanup_error);
    std::filesystem::remove(staging, cleanup_error);
    return written;
}
}
