// SPDX-License-Identifier: GPL-3.0-or-later
#include "environment/atmosphere.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace game_sa
{
namespace
{
constexpr double ground_radius_m = 6'371'000.0;
constexpr double atmosphere_height_m = 100'000.0;
constexpr double atmosphere_radius_m = ground_radius_m + atmosphere_height_m;
constexpr double rayleigh_scale_height_m = 8'000.0;
constexpr double mie_scale_height_m = 1'200.0;
constexpr double ozone_peak_m = 25'000.0;
constexpr double ozone_half_width_m = 15'000.0;
constexpr double solar_angular_radius = 0.265 * std::numbers::pi / 180.0;

// Sea-level coefficients in inverse meters for the reference clear atmosphere.
constexpr AtmosphericRgb rayleigh_extinction{5.802e-6, 13.558e-6, 33.100e-6};
constexpr AtmosphericRgb ozone_absorption{0.650e-6, 1.881e-6, 0.085e-6};
constexpr double mie_extinction = 4.440e-6;

struct Observer
{
    double radius_m;
    double horizon_cosine;
};

Observer observer_at(double height_m, double up_cosine)
{
    if (!std::isfinite(height_m) || !std::isfinite(up_cosine))
        throw std::invalid_argument("Atmospheric transmittance requires finite altitude and direction");

    height_m = std::clamp(height_m, 0.0, atmosphere_height_m);
    const double radius_m = ground_radius_m + height_m;
    const double tangent_distance_squared = height_m * (radius_m + ground_radius_m);
    return {radius_m, -std::sqrt(tangent_distance_squared) / radius_m};
}

AtmosphericRgb integrate(const Observer& observer, double up_cosine)
{
    if (up_cosine < observer.horizon_cosine)
        return {0.0, 0.0, 0.0};

    const double radial = observer.radius_m * up_cosine;
    const double outer_discriminant = radial * radial +
        (atmosphere_radius_m - observer.radius_m) * (atmosphere_radius_m + observer.radius_m);
    const double path_m = std::sqrt(outer_discriminant) - radial;
    // Composite Simpson integration resolves the near-surface aerosol layer at a fixed cost.
    constexpr int intervals = 128;
    const double step_m = path_m / intervals;
    double air = 0.0;
    double aerosols = 0.0;
    double ozone = 0.0;
    for (int i = 0; i <= intervals; ++i)
    {
        const double distance_m = i * step_m;
        const double weight = (i == 0 || i == intervals) ? 1.0 : (i % 2 == 0 ? 2.0 : 4.0);
        const double radius_squared = std::fma(distance_m, distance_m + 2.0 * radial,
            observer.radius_m * observer.radius_m);
        const double height_m = std::max(0.0, std::sqrt(radius_squared) - ground_radius_m);
        air += weight * std::exp(-height_m / rayleigh_scale_height_m);
        aerosols += weight * std::exp(-height_m / mie_scale_height_m);
        ozone += weight * std::max(1.0 - std::abs(height_m - ozone_peak_m) / ozone_half_width_m, 0.0);
    }

    AtmosphericRgb result{};
    for (std::size_t channel = 0; channel < result.size(); ++channel)
    {
        const double depth = (step_m / 3.0) * (rayleigh_extinction[channel] * air + mie_extinction * aerosols +
            ozone_absorption[channel] * ozone);
        result[channel] = std::exp(-depth);
    }
    return result;
}
}

AtmosphericRgb atmospheric_transmittance(double height_m, double up_cosine)
{
    return integrate(observer_at(height_m, up_cosine), std::clamp(up_cosine, -1.0, 1.0));
}

AtmosphericRgb solar_transmittance(double height_m, double sun_up_cosine)
{
    const auto observer = observer_at(height_m, sun_up_cosine);
    const double elevation = std::asin(std::clamp(sun_up_cosine, -1.0, 1.0));
    const double horizon = std::asin(observer.horizon_cosine);
    const double first_visible = std::clamp((horizon - elevation) / solar_angular_radius, -1.0, 1.0);
    if (first_visible == 1.0)
        return {0.0, 0.0, 0.0};

    const double disc_area = std::acos(first_visible) - first_visible * std::sqrt(1.0 - first_visible * first_visible);
    const double visible = std::max(disc_area, 0.0) / std::numbers::pi;
    // Integrate horizontal strips of the visible disc. The analytic exposed area fades to zero at contact.
    constexpr int strips = 5;
    AtmosphericRgb sum{};
    double weight_sum = 0.0;
    for (int i = 0; i < strips; ++i)
    {
        const double offset = first_visible + (i + 0.5) * (1.0 - first_visible) / strips;
        const double weight = std::sqrt(1.0 - offset * offset);
        const double direction = std::sin(elevation + offset * solar_angular_radius);
        const auto color = integrate(observer, direction);
        for (std::size_t channel = 0; channel < sum.size(); ++channel)
            sum[channel] += weight * color[channel];
        weight_sum += weight;
    }
    for (double& channel : sum)
        channel *= visible / weight_sum;
    return sum;
}
}
