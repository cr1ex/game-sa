// SPDX-License-Identifier: GPL-3.0-or-later
#include "render/scene.hpp"

#include <array>
#include <cmath>
#include <initializer_list>
#include <iostream>

namespace
{
using game_sa::FrameConstants;
using game_sa::SunShadowProjection;
using game_sa::Vec3;

Vec3 offset(Vec3 point, const std::array<float, 4>& axis, double distance)
{
    return {static_cast<float>(point.x + axis[0] * distance),
        static_cast<float>(point.y + axis[1] * distance),
        static_cast<float>(point.z + axis[2] * distance)};
}

Vec3 frustum_point(const FrameConstants& frame, double depth, int x, int y)
{
    auto point = offset({frame.eye_and_near[0], frame.eye_and_near[1], frame.eye_and_near[2]}, frame.forward, depth);
    const double half_height = depth / frame.up_and_projection_scale[3];
    point = offset(point, frame.right_and_inverse_aspect, x * half_height / frame.right_and_inverse_aspect[3]);
    return offset(point, frame.up_and_projection_scale, y * half_height);
}

double project_axis(Vec3 point, const std::array<float, 4>& row)
{
    return static_cast<double>(row[0]) * point.x + static_cast<double>(row[1]) * point.y +
        static_cast<double>(row[2]) * point.z + row[3];
}

std::array<double, 3> project(Vec3 point, const SunShadowProjection& projection)
{
    return {project_axis(point, projection.x), project_axis(point, projection.y), project_axis(point, projection.depth)};
}

bool covers_slice(const FrameConstants& frame, const SunShadowProjection& projection, float first, float last)
{
    for (const float depth : {first, last})
    {
        for (const int y : {-1, 1})
        {
            for (const int x : {-1, 1})
            {
                const auto clip = project(frustum_point(frame, depth, x, y), projection);
                if (!(std::abs(clip[0]) < 1 && std::abs(clip[1]) < 1 && clip[2] > 0 && clip[2] < 1))
                    return false;
            }
        }
    }
    return true;
}

bool covers_slices_and_casters()
{
    for (const auto size : {game_sa::RenderSize{1280, 720}, game_sa::RenderSize{540, 960}})
    {
        auto scene = game_sa::make_calibration_scene();
        const auto frame = game_sa::make_camera_frame({{2, 4, -3}, {4, 3, 1}, 55.f}, size, 12.0);
        const std::array receivers{frustum_point(frame, 10, 0, 0), frustum_point(frame, 50, 0, 0)};
        const std::array casters{offset(receivers[0], frame.sun_direction_and_intensity, 500),
            offset(receivers[1], frame.sun_direction_and_intensity, 500)};
        for (const auto caster : casters)
            scene.vertices.push_back({caster, {0, 1, 0}, {0.18f, 0.18f, 0.18f}, 1, 0});

        const auto cascades = game_sa::make_sun_shadow_cascades(game_sa::scene_bounds(scene), frame);
        const auto [overlap, split, fade, range] = cascades.view_depths;
        if (!(std::abs(split - 17.2286f) < 0.0001f && overlap < split && split < fade && fade < range && range == 100))
            return false;
        if (!covers_slice(frame, cascades.projections[0], frame.eye_and_near[3], split) ||
            !covers_slice(frame, cascades.projections[1], overlap, range))
            return false;

        for (std::size_t i = 0; i < casters.size(); ++i)
        {
            const Vec3 from_eye{casters[i].x - frame.eye_and_near[0], casters[i].y - frame.eye_and_near[1],
                casters[i].z - frame.eye_and_near[2]};
            const auto cast = project(casters[i], cascades.projections[i]);
            const auto receiver = project(receivers[i], cascades.projections[i]);
            if (!(project_axis(from_eye, frame.forward) > range &&
                std::abs(cast[0] - receiver[0]) < 0.00001 && std::abs(cast[1] - receiver[1]) < 0.00001 &&
                cast[2] > receiver[2] && cast[2] < 1))
                return false;
        }
    }
    return true;
}

bool snaps_to_texels()
{
    const auto bounds = game_sa::scene_bounds(game_sa::make_calibration_scene());
    constexpr game_sa::RenderSize size{1280, 720};
    const auto projection = [&](const game_sa::Camera& camera) {
        return game_sa::make_sun_shadow_cascades(bounds, game_sa::make_camera_frame(camera, size, 12.0)).projections;
    };
    const auto centered = projection({{0, 4, 0}, {0, 4, 1}, 44.f});
    const float texel_step = 2.f / GAME_SA_SUN_SHADOW_TILE_SIZE;
    const float metres_per_texel = texel_step / centered[0].x[0];
    const float sub_texel = 0.25f * metres_per_texel;
    const auto shifted = projection({{sub_texel, 4, 0}, {sub_texel, 4, 1}, 44.f});
    const float next_texel = 1.25f * metres_per_texel;
    const auto crossed = projection({{next_texel, 4, 0}, {next_texel, 4, 1}, 44.f});
    const auto rotated = projection({{0, 4, 0}, {1, 3, 1}, 44.f});
    for (std::size_t i = 0; i < centered.size(); ++i)
    {
        if (shifted[i].x != centered[i].x || shifted[i].y != centered[i].y ||
            rotated[i].x[0] != centered[i].x[0] || rotated[i].y[1] != centered[i].y[1])
            return false;
    }
    return std::abs(crossed[0].x[3] - centered[0].x[3] + texel_step) < 0.000001f;
}
}

int main()
{
    if (!covers_slices_and_casters())
    {
        std::cerr << "A cascade missed its frustum slice or a caster outside the camera range\n";
        return 1;
    }
    if (!snaps_to_texels())
    {
        std::cerr << "Camera motion changed the cascade scale or moved it off the texel grid\n";
        return 1;
    }
    std::cout << "Both cascade slices include offscreen casters. Sub-texel motion and one-texel snapping agree.\n";
}
