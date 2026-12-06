// SPDX-License-Identifier: GPL-3.0-or-later
#include "environment/atmosphere.hpp"
#include "render/scene.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <numbers>

namespace
{
bool verify_lut()
{
    const auto& lut = game_sa::clear_atmosphere_lut();
    constexpr double ground_radius_m = 6'371'000.0;
    constexpr int intervals = 128;
    constexpr double max_allowed_error = 0.003;
    double max_observed_error = 0.0;
    for (double height_m : {0.0, 1'500.0, 8'000.0, 35'000.0, 100'000.0})
    {
        const double radius_m = ground_radius_m + height_m;
        const double horizon = -std::sqrt(height_m * (radius_m + ground_radius_m)) / radius_m;
        if (lut.sample(height_m, horizon - 0.0001) != game_sa::AtmosphericRgb{})
        {
            std::cerr << "LUT leaked sunlight below the horizon at " << height_m << " m\n";
            return false;
        }
        for (int i = 0; i <= intervals; ++i)
        {
            const double fraction = static_cast<double>(i) / intervals;
            const double direction = std::lerp(horizon, 1.0, fraction * fraction);
            const auto expected = game_sa::atmospheric_transmittance(height_m, direction);
            const auto actual = lut.sample(height_m, direction);
            for (std::size_t channel = 0; channel < expected.size(); ++channel)
            {
                const double error = std::abs(actual[channel] - expected[channel]);
                if (!(error <= max_allowed_error))
                {
                    std::cerr << "LUT error " << error << " at " << height_m << " m, zenith cosine "
                        << direction << ", channel " << channel << '\n';
                    return false;
                }
                max_observed_error = std::max(max_observed_error, error);
            }
        }
    }
    std::cout << "LUT maximum absolute channel error vs CPU integration: " << max_observed_error << '\n';
    return true;
}

bool verify_photometric_reference()
{
    constexpr game_sa::RenderSize size{480, 270};
    constexpr game_sa::Camera above_air{{0, 100'000.f, 0}, {0, 100'000.f, 1}, 44.f};
    const auto above_frame = game_sa::make_camera_frame(above_air, size, 12.0);
    const auto above = game_sa::measure_solar_illuminance(above_frame);
    constexpr double solar_reference_lux = 127'500.0;
    constexpr double expected_pre_exposed = solar_reference_lux / (1.2 * 32'768.0);
    if (std::abs(above.direct_normal_lux - solar_reference_lux) > 0.1 ||
        std::abs(above_frame.sun_direction_and_intensity[3] - expected_pre_exposed) > 0.00001)
    {
        std::cerr << "The unattenuated solar illuminance or EV100 reference has changed\n";
        return false;
    }

    constexpr game_sa::Camera at_sea{{0, 0, 0}, {0, 0, 1}, 44.f};
    double previous_horizontal_lux = 0;
    for (double hour : {8.0, 9.0, 12.0})
    {
        const auto frame = game_sa::make_camera_frame(at_sea, size, hour);
        const auto beam = game_sa::measure_solar_illuminance(frame);
        const double up = frame.sun_direction_and_intensity[1];
        // The independent clear-air ray integral gives a reference outside the finite-disc transition.
        const auto direct = game_sa::atmospheric_transmittance(0.0, up);
        const double expected_normal_lux = solar_reference_lux *
            (0.2126 * direct[0] + 0.7152 * direct[1] + 0.0722 * direct[2]);
        if (std::abs(beam.direct_normal_lux - expected_normal_lux) > 500.0 ||
            std::abs(beam.direct_horizontal_lux - expected_normal_lux * up) > 500.0 * up ||
            beam.direct_horizontal_lux <= previous_horizontal_lux)
        {
            std::cerr << "Photometric reference mismatch at solar hour " << hour << '\n';
            return false;
        }
        previous_horizontal_lux = beam.direct_horizontal_lux;
        std::cout << "Solar hour " << hour << ": " << beam.direct_normal_lux << " lx normal, "
            << beam.direct_horizontal_lux << " lx horizontal\n";
    }
    const auto night = game_sa::measure_solar_illuminance(game_sa::make_camera_frame(at_sea, size, 0.0));
    if (night.direct_normal_lux != 0.0 || night.direct_horizontal_lux != 0.0)
    {
        std::cerr << "Direct sunlight remained at midnight\n";
        return false;
    }
    return true;
}
}

int main()
{
    using game_sa::AtmosphericRgb;
    using game_sa::atmospheric_transmittance;
    using game_sa::solar_transmittance;

    const auto zenith = atmospheric_transmittance(0.0, 1.0);
    // Closed-form optical depth through exponential air/aerosols and a triangular ozone layer.
    constexpr AtmosphericRgb rayleigh{5.802e-6, 13.558e-6, 33.100e-6};
    constexpr AtmosphericRgb ozone{0.650e-6, 1.881e-6, 0.085e-6};
    for (std::size_t channel = 0; channel < zenith.size(); ++channel)
    {
        const double expected = std::exp(-(rayleigh[channel] * 8'000.0 * (1.0 - std::exp(-100'000.0 / 8'000.0)) +
            4.440e-6 * 1'200.0 + ozone[channel] * 15'000.0));
        if (std::abs(zenith[channel] - expected) > 0.00015)
        {
            std::cerr << "Zenith transmittance at channel " << channel << " is " << zenith[channel]
                << ", expected " << expected << '\n';
            return 1;
        }
    }

    const auto low = atmospheric_transmittance(0.0, 0.08);
    const auto high = atmospheric_transmittance(8'000.0, 0.08);
    if (!(low[2] / low[0] < zenith[2] / zenith[0] && high[0] > low[0] && high[2] > low[2]) ||
        atmospheric_transmittance(0.0, -0.01) != AtmosphericRgb{} ||
        atmospheric_transmittance(12'000.0, -0.01)[0] <= 0.0 ||
        atmospheric_transmittance(100'000.0, 1.0) != AtmosphericRgb{1.0, 1.0, 1.0})
    {
        std::cerr << "Atmospheric extinction or the altitude-dependent horizon is inconsistent\n";
        return 1;
    }

    if (!verify_lut())
        return 1;

    constexpr auto radius = 0.265 * std::numbers::pi / 180.0;
    const auto eclipsed = solar_transmittance(0.0, -std::sin(radius * 1.01));
    const auto first_light = solar_transmittance(0.0, -std::sin(radius * 0.99));
    const auto half_disc = solar_transmittance(0.0, 0.0);
    const auto full_disc = solar_transmittance(0.0, std::sin(radius));
    if (eclipsed != AtmosphericRgb{} ||
        !(first_light[0] > 0.0 && first_light[0] < 0.01 * half_disc[0] && half_disc[0] < full_disc[0]))
    {
        std::cerr << "The solar disc does not transition continuously through the horizon\n";
        return 1;
    }

    const auto camera = game_sa::make_calibration_scene().camera;
    const auto noon = game_sa::make_camera_frame(camera, {480, 270}, 12.0);
    const auto night = game_sa::make_camera_frame(camera, {480, 270}, 0.0);
    const auto& noon_rgb = noon.sun_transmission;
    const auto& night_rgb = night.sun_transmission;
    if (!(noon_rgb[0] < 1.f && noon_rgb[0] > noon_rgb[1] && noon_rgb[1] > noon_rgb[2]) ||
        night_rgb[0] != 0.f || night_rgb[1] != 0.f || night_rgb[2] != 0.f)
    {
        std::cerr << "The scene frame does not carry atmospheric attenuation to the material shader\n";
        return 1;
    }
    return verify_photometric_reference() ? 0 : 1;
}
