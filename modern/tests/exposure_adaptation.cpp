// SPDX-License-Identifier: GPL-3.0-or-later
#include "render/exposure_adaptation.h"

#include <cmath>
#include <initializer_list>
#include <iostream>

namespace
{
bool compare_transition(float initial, float target, double time_constant)
{
    const double expected = target + (initial - target) * std::exp(-1.0 / time_constant);
    for (unsigned frames : {15u, 30u, 60u, 120u, 240u})
    {
        float exposure = initial;
        for (unsigned i = 0; i < frames; ++i)
            exposure = game_sa::adapt_exposure(exposure, target, 1.0f / static_cast<float>(frames));
        if (std::abs(exposure - expected) > 0.00005)
        {
            std::cerr << "EV100 after " << frames << " frames was " << exposure << ", expected " << expected << '\n';
            return false;
        }
    }

    float alternating = initial;
    for (unsigned i = 0; i < 25; ++i)
    {
        alternating = game_sa::adapt_exposure(alternating, target, 0.01f);
        alternating = game_sa::adapt_exposure(alternating, target, 0.03f);
    }
    if (std::abs(alternating - expected) > 0.00005 ||
        game_sa::adapt_exposure(initial, target, 0.f) != initial)
    {
        std::cerr << "The exposure response changed with irregular frame timing\n";
        return false;
    }
    std::cout << "EV100 " << initial << " toward " << target << " after 1 s gives " << alternating << '\n';
    return true;
}
}

int main()
{
    return compare_transition(13.75f, 3.75f, 2.0) && compare_transition(3.75f, 13.75f, 0.6) ? 0 : 1;
}
