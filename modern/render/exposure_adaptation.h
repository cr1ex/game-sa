// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#if defined(__cplusplus)
#include <cmath>

namespace game_sa
{
#endif
inline float adapt_exposure(float current_ev100, float target_ev100, float seconds)
{
#if defined(__cplusplus)
    using std::exp;
#endif
    // A brighter scene raises the target EV. Use a longer time constant when the scene darkens.
    const float time_constant = target_ev100 > current_ev100 ? 0.6f : 2.0f;
    return current_ev100 + (target_ev100 - current_ev100) * (1.0f - exp(-seconds / time_constant));
}
#if defined(__cplusplus)
}
#endif
