// SPDX-License-Identifier: GPL-3.0-or-later
#include "environment/atmosphere.hpp"
#include "environment/atmosphere_constants.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace game_sa
{
namespace
{
constexpr double ground_radius_m = GAME_SA_ATMOSPHERE_GROUND_RADIUS;
constexpr double atmosphere_height_m = GAME_SA_ATMOSPHERE_HEIGHT;
constexpr double atmosphere_radius_m = ground_radius_m + atmosphere_height_m;
const double top_tangent_m = std::sqrt(atmosphere_height_m * (atmosphere_radius_m + ground_radius_m));
constexpr double rayleigh_scale_height_m = GAME_SA_RAYLEIGH_SCALE_HEIGHT;
constexpr double mie_scale_height_m = GAME_SA_MIE_SCALE_HEIGHT;
constexpr double ozone_peak_m = GAME_SA_OZONE_PEAK_HEIGHT;
constexpr double ozone_half_width_m = GAME_SA_OZONE_HALF_WIDTH;
constexpr double solar_angular_radius = GAME_SA_SOLAR_ANGULAR_RADIUS_DEGREES * std::numbers::pi / 180.0;

// Sea-level coefficients in inverse meters for the reference clear atmosphere.
constexpr AtmosphericRgb rayleigh_extinction{GAME_SA_RAYLEIGH_EXTINCTION};
constexpr AtmosphericRgb ozone_absorption{GAME_SA_OZONE_ABSORPTION};
constexpr double mie_extinction = GAME_SA_MIE_EXTINCTION;

struct Observer
{
    double radius_m;
    double tangent_m;

    double horizon_cosine() const { return -tangent_m / radius_m; }
};

Observer observer_at(double height_m, double up_cosine)
{
    if (!std::isfinite(height_m) || !std::isfinite(up_cosine))
        throw std::invalid_argument("Atmospheric transmittance requires finite altitude and direction");

    height_m = std::clamp(height_m, 0.0, atmosphere_height_m);
    const double radius_m = ground_radius_m + height_m;
    const double tangent_distance_squared = height_m * (radius_m + ground_radius_m);
    return {radius_m, std::sqrt(tangent_distance_squared)};
}

double top_radius_squared_difference(const Observer& observer)
{
    return (atmosphere_radius_m - observer.radius_m) * (atmosphere_radius_m + observer.radius_m);
}

double path_to_top(const Observer& observer, double up_cosine)
{
    const double radial = observer.radius_m * up_cosine;
    const double difference = top_radius_squared_difference(observer);
    const double root = std::sqrt(radial * radial + difference);
    return radial > 0.0 ? difference / (root + radial) : root - radial;
}

AtmosphericRgb integrate(const Observer& observer, double up_cosine)
{
    if (up_cosine < observer.horizon_cosine())
        return {0.0, 0.0, 0.0};

    const double radial = observer.radius_m * up_cosine;
    // Composite Simpson integration resolves the near-surface aerosol layer at a fixed cost.
    constexpr int intervals = 128;
    const double step_m = path_to_top(observer, up_cosine) / intervals;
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

TransmittanceLut::TransmittanceLut()
{
    // Rows are uniform in the ground tangent distance. Each row spans the path
    // from its zenith to its horizon, with only rays that reach the atmosphere top.
    for (std::size_t row = 0; row < rows; ++row)
    {
        const double tangent_m = top_tangent_m * (static_cast<double>(row) / (rows - 1));
        const double radius_m = std::hypot(ground_radius_m, tangent_m);
        const double height_m = tangent_m * tangent_m / (radius_m + ground_radius_m);
        const auto observer = observer_at(height_m, 1.0);
        const double shortest_m = atmosphere_radius_m - observer.radius_m;
        const double longest_m = observer.tangent_m + top_tangent_m;
        const double difference = top_radius_squared_difference(observer);
        for (std::size_t column = 0; column < columns; ++column)
        {
            const double path_m = std::lerp(shortest_m, longest_m, static_cast<double>(column) / (columns - 1));
            const double up_cosine = path_m == 0.0 ? 1.0 : std::clamp(
                (difference - path_m * path_m) / (2.0 * observer.radius_m * path_m), observer.horizon_cosine(), 1.0);
            const auto color = integrate(observer, up_cosine);
            auto& entry = values_[row][column];
            for (std::size_t channel = 0; channel < entry.size(); ++channel)
                entry[channel] = static_cast<float>(color[channel]);
        }
    }
}

AtmosphericRgb TransmittanceLut::sample(double height_m, double up_cosine) const
{
    const auto observer = observer_at(height_m, up_cosine);
    up_cosine = std::clamp(up_cosine, -1.0, 1.0);
    if (up_cosine < observer.horizon_cosine())
        return {0.0, 0.0, 0.0};

    const double shortest_m = atmosphere_radius_m - observer.radius_m;
    const double longest_m = observer.tangent_m + top_tangent_m;
    const double path_m = path_to_top(observer, up_cosine);
    const double u = std::clamp((path_m - shortest_m) / (longest_m - shortest_m), 0.0, 1.0) * (columns - 1);
    const double v = std::clamp(observer.tangent_m / top_tangent_m, 0.0, 1.0) * (rows - 1);
    const auto column = static_cast<std::size_t>(u);
    const auto row = static_cast<std::size_t>(v);
    const auto next_column = std::min(column + 1, columns - 1);
    const auto next_row = std::min(row + 1, rows - 1);
    const auto du = static_cast<float>(u - column);
    const auto dv = static_cast<float>(v - row);

    AtmosphericRgb result{};
    for (std::size_t channel = 0; channel < result.size(); ++channel)
    {
        const float lower = std::lerp(values_[row][column][channel], values_[row][next_column][channel], du);
        const float upper = std::lerp(values_[next_row][column][channel], values_[next_row][next_column][channel], du);
        result[channel] = std::lerp(lower, upper, dv);
    }
    return result;
}

const TransmittanceLut& clear_atmosphere_lut()
{
    static const TransmittanceLut transmittance;
    return transmittance;
}

AtmosphericRgb solar_transmittance(double height_m, double sun_up_cosine)
{
    const auto observer = observer_at(height_m, sun_up_cosine);
    const double elevation = std::asin(std::clamp(sun_up_cosine, -1.0, 1.0));
    const double horizon = std::asin(observer.horizon_cosine());
    const double first_visible = std::clamp((horizon - elevation) / solar_angular_radius, -1.0, 1.0);
    if (first_visible == 1.0)
        return {0.0, 0.0, 0.0};

    const double disc_area = std::acos(first_visible) - first_visible * std::sqrt(1.0 - first_visible * first_visible);
    const double visible = std::max(disc_area, 0.0) / std::numbers::pi;
    // Integrate horizontal strips of the visible disc. The analytic exposed area fades to zero at contact.
    constexpr int strips = 5;
    const auto& transmittance = clear_atmosphere_lut();
    AtmosphericRgb sum{};
    double weight_sum = 0.0;
    for (int i = 0; i < strips; ++i)
    {
        const double offset = first_visible + (i + 0.5) * (1.0 - first_visible) / strips;
        const double weight = std::sqrt(1.0 - offset * offset);
        const double direction = std::sin(elevation + offset * solar_angular_radius);
        const auto color = transmittance.sample(height_m, direction);
        for (std::size_t channel = 0; channel < sum.size(); ++channel)
            sum[channel] += weight * color[channel];
        weight_sum += weight;
    }
    for (double& channel : sum)
        channel *= visible / weight_sum;
    return sum;
}
}
