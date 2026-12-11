// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "render/exposure_constants.h"
#include "render/sun_shadow_constants.h"

#include <array>
#include <cstdint>
#include <vector>

namespace game_sa
{
struct Vec3
{
    float x;
    float y;
    float z;
};

struct Vertex
{
    Vec3 position;
    Vec3 normal;
    Vec3 base_color;
    float roughness;
    float metallic;
    Vec3 emissive{};
};

struct Camera
{
    Vec3 eye;
    Vec3 target;
    float vertical_fov_degrees;
};

struct SpotCone
{
    Vec3 direction{};
    float inner_cosine = 1;
    float outer_cosine = -1; // A negative value selects isotropic emission.
};

struct PointLight
{
    Vec3 position{};
    float intensity_cd = 0;
    Vec3 color{1, 1, 1}; // Linear sRGB at unit photopic luminance.
    SpotCone cone{};
};

inline constexpr unsigned point_light_min_kelvin = 1'667;
inline constexpr unsigned point_light_max_kelvin = 25'000;

struct Scene
{
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
    Camera camera{};
    PointLight point_light{};
};

struct RenderSize
{
    std::uint32_t width;
    std::uint32_t height;
};

inline constexpr unsigned pilot_exposure_ev100 = GAME_SA_REFERENCE_EV100;
inline constexpr double pilot_pre_exposure = 1.0 / (1.2 * (1u << pilot_exposure_ev100));

constexpr double linear_srgb_luminance(double red, double green, double blue)
{
    return GAME_SA_LUMA_RED * red + GAME_SA_LUMA_GREEN * green + GAME_SA_LUMA_BLUE * blue;
}

struct alignas(16) FrameConstants
{
    std::array<float, 4> eye_and_near;
    std::array<float, 4> right_and_inverse_aspect;
    std::array<float, 4> up_and_projection_scale;
    std::array<float, 4> forward;
    std::array<float, 4> sun_direction_and_intensity; // xyz direction, w pre-exposed illuminance before the atmosphere
    std::array<float, 4> sun_transmission;
    float reference_ibl_radiance = 0; // Pre-exposed radiance of the uniform calibration environment.
};

static_assert(sizeof(Vertex) == 56);
static_assert(sizeof(FrameConstants) == 112);

struct alignas(16) SunShadowProjection
{
    std::array<float, 4> x;
    std::array<float, 4> y;
    std::array<float, 4> depth;
    bool operator==(const SunShadowProjection&) const = default;
};

static_assert(sizeof(SunShadowProjection) == 48);

struct alignas(16) SpotShadowProjection
{
    std::array<float, 4> position_and_near;
    std::array<float, 4> right;
    std::array<float, 4> down;
    std::array<float, 4> forward;
};

static_assert(sizeof(SpotShadowProjection) == 64);

struct alignas(16) SunShadowCascades
{
    std::array<SunShadowProjection, GAME_SA_SUN_SHADOW_CASCADES> projections;
    // Camera-space distances in meters: overlap start, split, fade start, shadow range.
    std::array<float, 4> view_depths;
    bool operator==(const SunShadowCascades&) const = default;
};

static_assert(sizeof(SunShadowCascades) == 112);

struct SceneBounds
{
    Vec3 lower;
    Vec3 upper;
};

struct SolarIlluminance
{
    double direct_normal_lux;
    double direct_horizontal_lux;
};

Scene make_calibration_scene();
Vec3 blackbody_light_color(unsigned kelvin);
FrameConstants make_camera_frame(const Camera& camera, RenderSize size, double local_solar_hour);
SceneBounds scene_bounds(const Scene& scene);
bool has_direct_sunlight(const FrameConstants& frame);
SunShadowCascades make_sun_shadow_cascades(const SceneBounds& bounds, const FrameConstants& frame);
SpotShadowProjection make_spot_shadow_projection(const PointLight& light);
SolarIlluminance measure_solar_illuminance(const FrameConstants& frame);
}
