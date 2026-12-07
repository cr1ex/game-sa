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

SunShadowProjection make_sun_shadow_projection(const Scene& scene, const FrameConstants& frame,
    std::uint32_t resolution)
{
    const auto& light = frame.sun_direction_and_intensity;
    const Vec3 sun = normalize({light[0], light[1], light[2]});
    const Vec3 reference_up = std::abs(sun.y) < 0.98f ? Vec3{0,1,0} : Vec3{1,0,0};
    const Vec3 right = normalize(cross(reference_up, sun));
    const Vec3 down = cross(right, sun);
    const std::array axes{right, down, sun};
    constexpr double infinity = std::numeric_limits<double>::infinity();
    std::array low{infinity, infinity, infinity};
    std::array high{-infinity, -infinity, -infinity};
    for (const auto& vertex : scene.vertices)
    {
        for (std::size_t axis = 0; axis < axes.size(); ++axis)
        {
            const auto light_coordinate = dot(vertex.position, axes[axis]);
            low[axis] = std::min(low[axis], light_coordinate);
            high[axis] = std::max(high[axis], light_coordinate);
        }
    }

    const double span = std::max({high[0] - low[0], high[1] - low[1], 1.0});
    const double half_extent = 0.5 * span + std::max(0.05, 2.0 * span / resolution);
    const double texel = 2.0 * half_extent / resolution;
    const auto row = [](Vec3 axis, double scale, double offset) {
        auto result = vector_and_scalar(multiply(axis, static_cast<float>(scale)), static_cast<float>(offset));
        if (!std::all_of(result.begin(), result.end(), [](float value) { return std::isfinite(value); }))
            throw std::runtime_error("Sun shadow projection exceeds the supported scene range");
        return result;
    };
    const auto center = [&](std::size_t axis) {
        return std::round(0.5 * (low[axis] + high[axis]) / texel) * texel;
    };

    // Light-facing points have larger depth to match the reversed-Z depth test.
    const double depth_margin = std::max(0.1, 0.01 * (high[2] - low[2]));
    const double depth_scale = 1.0 / (high[2] - low[2] + 2.0 * depth_margin);
    return {row(right, 1.0 / half_extent, -center(0) / half_extent),
        row(down, 1.0 / half_extent, -center(1) / half_extent),
        row(sun, depth_scale, -(low[2] - depth_margin) * depth_scale)};
}
}
