// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <cstddef>

namespace game_sa
{
using AtmosphericRgb = std::array<double, 3>;

// Fraction of incident light reaching the point, in linear RGB. Height is above sea level.
AtmosphericRgb atmospheric_transmittance(double height_m, double up_cosine);

class TransmittanceLut
{
public:
    static constexpr std::size_t columns = 256;
    static constexpr std::size_t rows = 64;
    using Texels = std::array<std::array<std::array<float, 3>, columns>, rows>;

    TransmittanceLut();
    AtmosphericRgb sample(double height_m, double up_cosine) const;
    const Texels& texels() const { return values_; }

private:
    Texels values_{};
};

const TransmittanceLut& clear_atmosphere_lut();

// Direct sunlight averaged over the finite solar disc, including any part below the spherical horizon.
AtmosphericRgb solar_transmittance(double height_m, double sun_up_cosine);
}
