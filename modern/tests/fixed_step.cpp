// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/fixed_step.hpp"

#include <chrono>
#include <iostream>

int main()
{
    using namespace std::chrono_literals;

    for (int hz : {30, 60, 120, 144})
    {
        game_sa::FixedStep clock;
        unsigned total = 0;
        for (int frame = 0; frame < hz; ++frame)
        {
            const auto step = clock.advance(1'000'000'000ns * (frame + 1) / hz - 1'000'000'000ns * frame / hz);
            if (step.skipped_ticks != 0 || step.elapsed_was_clamped || step.interpolation < 0 || step.interpolation >= 1)
            {
                std::cerr << "An ordinary frame was lost or interpolated outside bounds at " << hz << " Hz\n";
                return 1;
            }
            total += step.ticks;
        }
        if (total != 60 || clock.advance(0ns).ticks != 0)
        {
            std::cerr << "The same second produced " << total << " ticks at " << hz << " Hz\n";
            return 1;
        }
    }

    game_sa::FixedStep clock;
    const auto hitch = clock.advance(1s);
    const auto resumed = clock.advance(17ms);
    if (!hitch.elapsed_was_clamped || hitch.ticks != 4 || hitch.skipped_ticks != 11 || resumed.ticks != 1)
    {
        std::cerr << "Catch-up overflow or pause handling carried an unbounded tick debt into the next frame\n";
        return 1;
    }
}
