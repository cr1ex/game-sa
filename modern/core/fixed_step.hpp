// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>

namespace game_sa
{
struct FrameStep
{
    std::uint32_t ticks;
    std::uint32_t skipped_ticks;
    double interpolation;
    bool elapsed_was_clamped;
};

class FixedStep
{
public:
    static constexpr std::uint32_t ticks_per_second = 60;
    static constexpr std::uint32_t max_ticks_per_frame = 4;
    static constexpr auto max_frame_elapsed = std::chrono::milliseconds(250);

    FrameStep advance(std::chrono::nanoseconds elapsed)
    {
        constexpr std::uint64_t units_per_tick = 1'000'000'000;
        const auto limit = std::chrono::duration_cast<std::chrono::nanoseconds>(max_frame_elapsed);
        const auto bounded = std::clamp(elapsed, std::chrono::nanoseconds::zero(), limit);
        // Accumulate in 1/60 nanosecond units so 60 ticks take exactly one second.
        remainder_ += static_cast<std::uint64_t>(bounded.count()) * ticks_per_second;
        const auto due = static_cast<std::uint32_t>(remainder_ / units_per_tick);
        const auto count = std::min(due, max_ticks_per_frame);
        remainder_ %= units_per_tick;
        return {count, due - count, static_cast<double>(remainder_) / units_per_tick, elapsed != bounded};
    }

private:
    std::uint64_t remainder_ = 0;
};
}
