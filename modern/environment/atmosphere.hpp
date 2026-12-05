// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>

namespace game_sa
{
using AtmosphericRgb = std::array<double, 3>;

// Fraction of incident light reaching the point, in linear RGB. Height is above sea level.
AtmosphericRgb atmospheric_transmittance(double height_m, double up_cosine);

// Direct sunlight averaged over the finite solar disc, including any part below the spherical horizon.
AtmosphericRgb solar_transmittance(double height_m, double sun_up_cosine);
}
