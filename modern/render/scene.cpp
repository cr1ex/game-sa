// SPDX-License-Identifier: GPL-3.0-or-later
#include "render/scene.hpp"
#include "environment/atmosphere.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace game_sa
{
namespace
{
// Direct normal illuminance at the top of the atmosphere in the pilot's neutral daylight model.
constexpr double solar_illuminance_toa_lux = 127'500.0;

struct Material
{
    Vec3 color;
    float roughness;
    float metallic;
};

Vec3 add(Vec3 a, Vec3 b)
{
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}

Vec3 multiply(Vec3 vector, float scale)
{
    return {vector.x * scale, vector.y * scale, vector.z * scale};
}

Vec3 cross(Vec3 a, Vec3 b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

Vec3 normalize(Vec3 v)
{
    return multiply(v, 1.0f / std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z));
}

double dot(Vec3 a, Vec3 b)
{
    return static_cast<double>(a.x) * b.x + static_cast<double>(a.y) * b.y + static_cast<double>(a.z) * b.z;
}

double furthest_along(const SceneBounds& bounds, Vec3 axis)
{
    const Vec3 extreme{axis.x >= 0 ? bounds.upper.x : bounds.lower.x,
        axis.y >= 0 ? bounds.upper.y : bounds.lower.y,
        axis.z >= 0 ? bounds.upper.z : bounds.lower.z};
    return dot(extreme, axis);
}

void quad(Scene& scene, const std::array<Vec3, 4>& points, Vec3 normal, Material material)
{
    const auto base = static_cast<std::uint32_t>(scene.vertices.size());
    for (const Vec3 p : points)
        scene.vertices.push_back({p, normal, material.color, material.roughness, material.metallic});
    scene.indices.insert(scene.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
}

void plinth(Scene& scene, float x, float z, Material material)
{
    const float l = x - 0.83f;
    const float r = x + 0.83f;
    const float b = z - 0.83f;
    const float f = z + 0.83f;
    constexpr float h = 0.26f;
    quad(scene, {{{l,h,f}, {r,h,f}, {r,h,b}, {l,h,b}}}, {0,1,0}, material);
    quad(scene, {{{l,0,f}, {r,0,f}, {r,h,f}, {l,h,f}}}, {0,0,1}, material);
    quad(scene, {{{r,0,b}, {l,0,b}, {l,h,b}, {r,h,b}}}, {0,0,-1}, material);
    quad(scene, {{{r,0,f}, {r,0,b}, {r,h,b}, {r,h,f}}}, {1,0,0}, material);
    quad(scene, {{{l,0,b}, {l,0,f}, {l,h,f}, {l,h,b}}}, {-1,0,0}, material);
}

void sphere(Scene& scene, Vec3 center, float radius, Material material)
{
    constexpr auto pi = std::numbers::pi_v<float>;
    constexpr std::uint32_t latitudes = 24;
    constexpr std::uint32_t longitudes = 32;
    const auto base = static_cast<std::uint32_t>(scene.vertices.size());

    for (std::uint32_t row = 0; row <= latitudes; ++row)
    {
        const float polar = pi * row / latitudes;
        for (std::uint32_t col = 0; col <= longitudes; ++col)
        {
            const float azimuth = 2 * pi * col / longitudes;
            const Vec3 normal{
                std::sin(polar) * std::cos(azimuth), std::cos(polar), std::sin(polar) * std::sin(azimuth)
            };
            scene.vertices.push_back({
                add(center, multiply(normal, radius)), normal, material.color, material.roughness, material.metallic
            });
        }
    }

    for (std::uint32_t row = 0; row < latitudes; ++row)
    {
        for (std::uint32_t col = 0; col < longitudes; ++col)
        {
            const auto upper = base + row * (longitudes + 1) + col;
            const auto lower = upper + longitudes + 1;
            if (row != 0)
                scene.indices.insert(scene.indices.end(), {upper, upper + 1, lower});
            if (row + 1 != latitudes)
                scene.indices.insert(scene.indices.end(), {lower, upper + 1, lower + 1});
        }
    }
}

std::array<float, 4> vector_and_scalar(Vec3 v, float scalar)
{
    return {v.x, v.y, v.z, scalar};
}
}

Scene make_calibration_scene()
{
    Scene result;
    result.camera = {{3.4f, 3.8f, 10.1f}, {0, 0.74f, 0}, 32.f};
    quad(result, {{{-180,0,180}, {180,0,180}, {180,0,-180}, {-180,0,-180}}},
        {0,1,0}, {{0.115f,0.146f,0.146f},0.86f,0.0f});

    constexpr std::array<Material, 4> samples{{
        {{0.18f,0.18f,0.18f},0.79f,0.0f},
        {{0.07f,0.31f,0.35f},0.24f,0.0f},
        {{0.90f,0.35f,0.18f},0.32f,1.0f},
        {{0.67f,0.71f,0.75f},0.52f,1.0f},
    }};

    // The row runs across the view while preserving a small depth offset between stands.
    for (std::size_t i = 0; i < samples.size(); ++i)
    {
        const float x = 1.98f * (static_cast<float>(i) - 1.5f);
        const float z = -0.22f * x;
        plinth(result, x, z, {{0.25f,0.25f,0.22f},0.86f,0.0f});
        sphere(result, {x,0.94f,z}, 0.68f, samples[i]);
    }
    return result;
}

Vec3 blackbody_light_color(unsigned kelvin)
{
    if (kelvin < point_light_min_kelvin || kelvin > point_light_max_kelvin)
        throw std::invalid_argument("Point-light temperature is outside the supported Planckian range");

    // Kang et al. (2002) fit the Planckian locus in CIE 1931 xy.
    const double k = 1'000.0 / kelvin;
    const double x = kelvin <= 4'000
        ? ((-0.2661239 * k - 0.2343580) * k + 0.8776956) * k + 0.179910
        : ((-3.0258469 * k + 2.1070379) * k + 0.2226347) * k + 0.240390;
    double y;
    if (kelvin <= 2'222)
        y = ((-1.1063814 * x - 1.34811020) * x + 2.18555832) * x - 0.20219683;
    else if (kelvin <= 4'000)
        y = ((-0.9549476 * x - 1.37418593) * x + 2.09137015) * x - 0.16748867;
    else
        y = ((3.0817580 * x - 5.87338670) * x + 3.75112997) * x - 0.37001483;

    // Convert xyY at Y = 1 to linear sRGB. Clamp negative channels at the gamut boundary.
    const double cie_x = x / y;
    const double cie_z = (1 - x - y) / y;
    const double red = std::max(0.0, 3.2404542 * cie_x - 1.5371385 - 0.4985314 * cie_z);
    const double green = std::max(0.0, -0.9692660 * cie_x + 1.8760108 + 0.0415560 * cie_z);
    const double blue = std::max(0.0, 0.0556434 * cie_x - 0.2040259 + 1.0572252 * cie_z);
    const double luminance = linear_srgb_luminance(red, green, blue);
    return {static_cast<float>(red / luminance), static_cast<float>(green / luminance),
        static_cast<float>(blue / luminance)};
}

FrameConstants make_camera_frame(const Camera& camera, RenderSize size, double local_solar_hour)
{
    constexpr float pi = std::numbers::pi_v<float>;
    const Vec3 eye = camera.eye;
    const Vec3 forward = normalize(add(camera.target, multiply(eye, -1)));
    const Vec3 right = normalize(cross(forward, {0,1,0}));
    const Vec3 up = cross(right, forward);

    // One fixed autumn declination exercises the frame contract before astronomical ephemerides are added.
    constexpr float latitude = 57.6f * pi / 180.f;
    constexpr float declination = -14.f * pi / 180.f;
    const float angle = static_cast<float>(std::remainder(local_solar_hour - 12, 24.0) * std::numbers::pi / 12);
    const Vec3 sun{
        -std::cos(declination) * std::sin(angle),
        std::sin(latitude)*std::sin(declination) + std::cos(latitude)*std::cos(declination)*std::cos(angle),
        std::sin(latitude)*std::cos(declination)*std::cos(angle) - std::cos(latitude)*std::sin(declination)
    };
    const auto transmission = solar_transmittance(eye.y, sun.y);
    const Vec3 sunlight{static_cast<float>(transmission[0]), static_cast<float>(transmission[1]),
        static_cast<float>(transmission[2])};
    return {
        vector_and_scalar(eye, 0.1f),
        vector_and_scalar(right, static_cast<float>(size.height) / static_cast<float>(size.width)),
        vector_and_scalar(up, 1.0f / std::tan(camera.vertical_fov_degrees * pi / 360.0f)),
        vector_and_scalar(forward, 0),
        vector_and_scalar(sun, static_cast<float>(solar_illuminance_toa_lux * pilot_pre_exposure)),
        vector_and_scalar(sunlight, 0),
    };
}

SolarIlluminance measure_solar_illuminance(const FrameConstants& frame)
{
    const auto& transmission = frame.sun_transmission;
    const double photopic_transmission = linear_srgb_luminance(transmission[0], transmission[1], transmission[2]);
    const double direct_normal_lux = solar_illuminance_toa_lux * photopic_transmission;
    const double upward_projection = std::max(frame.sun_direction_and_intensity[1], 0.f);
    return {direct_normal_lux, direct_normal_lux * upward_projection};
}

SceneBounds scene_bounds(const Scene& scene)
{
    constexpr float infinity = std::numeric_limits<float>::infinity();
    SceneBounds bounds{{infinity, infinity, infinity}, {-infinity, -infinity, -infinity}};
    for (const auto& vertex : scene.vertices)
    {
        const auto point = vertex.position;
        bounds.lower = {std::min(bounds.lower.x, point.x), std::min(bounds.lower.y, point.y),
            std::min(bounds.lower.z, point.z)};
        bounds.upper = {std::max(bounds.upper.x, point.x), std::max(bounds.upper.y, point.y),
            std::max(bounds.upper.z, point.z)};
    }
    return bounds;
}

bool has_direct_sunlight(const FrameConstants& frame)
{
    const auto& transmission = frame.sun_transmission;
    return transmission[0] > 0 || transmission[1] > 0 || transmission[2] > 0;
}

SpotShadowProjection make_spot_shadow_projection(const PointLight& light)
{
    constexpr float near = 0.02f;
    const double cosine = light.cone.outer_cosine;
    if (!(cosine > 0 && cosine < 1) || !(dot(light.cone.direction, light.cone.direction) > 0))
        throw std::invalid_argument("Spotlight shadow projection requires a direction and an outer half-angle below 90 degrees");

    const float scale = static_cast<float>(cosine / std::sqrt(1 - cosine * cosine));
    const Vec3 forward = normalize(light.cone.direction);
    const Vec3 reference_up = std::abs(forward.y) < 0.98f ? Vec3{0, 1, 0} : Vec3{1, 0, 0};
    const Vec3 right = normalize(cross(forward, reference_up));
    const Vec3 down = cross(forward, right);
    return {vector_and_scalar(light.position, near), vector_and_scalar(multiply(right, scale), 0),
        vector_and_scalar(multiply(down, scale), 0), vector_and_scalar(forward, 0)};
}

SunShadowCascades make_sun_shadow_cascades(const SceneBounds& bounds, const FrameConstants& frame)
{
    constexpr double range = 100.0;
    constexpr double split_weight = 0.7;
    constexpr double overlap = 0.1;
    constexpr double tile_size = GAME_SA_SUN_SHADOW_TILE_SIZE;
    const double near = frame.eye_and_near[3];
    const double split = std::lerp(0.5 * (near + range), std::sqrt(near * range), split_weight);
    const double overlap_start = std::lerp(split, near, overlap);
    const double fade_start = std::lerp(range, split, overlap);
    const double tan_y = 1.0 / frame.up_and_projection_scale[3];
    const double tan_x = tan_y / frame.right_and_inverse_aspect[3];
    const double diagonal_squared = tan_x * tan_x + tan_y * tan_y;
    const Vec3 eye{frame.eye_and_near[0], frame.eye_and_near[1], frame.eye_and_near[2]};
    const Vec3 forward{frame.forward[0], frame.forward[1], frame.forward[2]};
    const auto& light = frame.sun_direction_and_intensity;
    const Vec3 sun = normalize({light[0], light[1], light[2]});
    const Vec3 reference_up = std::abs(sun.y) < 0.98f ? Vec3{0,1,0} : Vec3{1,0,0};
    const Vec3 right = normalize(cross(reference_up, sun));
    const Vec3 down = cross(right, sun);
    const double scene_low = -furthest_along(bounds, multiply(sun, -1));
    const double scene_high = furthest_along(bounds, sun);

    const auto row = [](Vec3 axis, double scale, double offset) {
        auto result = vector_and_scalar(multiply(axis, static_cast<float>(scale)), static_cast<float>(offset));
        if (!std::all_of(result.begin(), result.end(), [](float value) { return std::isfinite(value); }))
            throw std::runtime_error("Sun shadow projection exceeds the supported scene range");
        return result;
    };
    const auto fit = [&](double first, double last) {
        // The smallest sphere centered on the view axis covers the near and far corners.
        const double distance = std::min(last, 0.5 * (first + last) * (1.0 + diagonal_squared));
        const auto corner_radius = [&](double depth) {
            const double offset = depth - distance;
            return std::sqrt(offset * offset + depth * depth * diagonal_squared);
        };
        const double radius = std::max(corner_radius(first), corner_radius(last));
        // Leave two texels on each side for snapping and the PCF taps.
        const double half_extent = radius * tile_size / (tile_size - 4.0);
        const double texel = 2.0 * half_extent / tile_size;
        const auto center_along = [&](Vec3 axis) { return dot(eye, axis) + distance * dot(forward, axis); };
        const auto snapped_row = [&](Vec3 axis) {
            const double snapped = std::round(center_along(axis) / texel) * texel;
            return row(axis, 1.0 / half_extent, -snapped / half_extent);
        };

        // Retain the depth of casters outside the camera slice. Light-facing points have larger depth.
        const double center_depth = center_along(sun);
        const double low = std::min(scene_low, center_depth - radius);
        const double high = std::max(scene_high, center_depth + radius);
        const double depth_margin = std::max(0.1, 0.01 * (high - low));
        const double depth_scale = 1.0 / (high - low + 2.0 * depth_margin);
        return SunShadowProjection{snapped_row(right), snapped_row(down), row(sun, depth_scale,
            -(low - depth_margin) * depth_scale)};
    };

    return {{fit(near, split), fit(overlap_start, range)}, {static_cast<float>(overlap_start),
        static_cast<float>(split), static_cast<float>(fade_start), static_cast<float>(range)}};
}
}
