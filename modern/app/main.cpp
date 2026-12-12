// SPDX-License-Identifier: GPL-3.0-or-later
#include "assets/scene_pack.hpp"
#include "core/fixed_step.hpp"
#include "render/scene.hpp"
#if defined(GAME_SA_WITH_VULKAN)
#include "rhi/vulkan/pilot_renderer.hpp"
#endif
#if defined(GAME_SA_WITH_VULKAN_WINDOW)
#include "platform/sdl/pilot_window.hpp"
#endif

#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <iostream>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace
{
struct Options
{
    game_sa::RenderSize size{960, 540};
    double hour = 12;
    unsigned time_scale = 1;
    unsigned fps = 60;
    std::filesystem::path scene_pack;
    std::filesystem::path output;
    std::filesystem::path sky_cubemap;
    std::filesystem::path prefilter_input;
    std::filesystem::path prefilter_output;
    std::filesystem::path brdf_lut;
    float ibl_luminance_cd_m2 = 0;
    std::optional<game_sa::PointLight> point_light;
    std::optional<unsigned> point_light_kelvin;
    std::optional<game_sa::SpotCone> spot_cone;
    bool window = false;
    bool measure_exposure = false;
    bool auto_exposure = false;
    bool sun_shadows = false;
    bool spot_shadows = false;
    bool help = false;
};

unsigned number(std::string_view text, unsigned min, unsigned max, std::string_view flag)
{
    unsigned value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || value < min || value > max)
        throw std::invalid_argument(std::string(flag) + " must be an integer in [" +
            std::to_string(min) + ", " + std::to_string(max) + "]");
    return value;
}

double decimal_hour(std::string_view text)
{
    double hour = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), hour);
    if (error != std::errc{} || end != text.data() + text.size() || !(hour >= 0 && hour < 24))
        throw std::invalid_argument("--hour must be a decimal solar hour in [0, 24)");
    return hour;
}

template <std::size_t Count>
std::array<float, Count> finite_arguments(char** values, const char* error_message)
{
    std::array<float, Count> components{};
    for (std::size_t index = 0; index < components.size(); ++index)
    {
        const std::string_view text(values[index]);
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), components[index]);
        if (error != std::errc{} || end != text.data() + text.size() || !std::isfinite(components[index]))
            throw std::invalid_argument(error_message);
    }
    return components;
}

game_sa::PointLight parse_point_light(char** values)
{
    const auto [x, y, z, candela] = finite_arguments<4>(values,
        "--point-light requires four finite numbers (X Y Z CANDELA)");
    if (std::abs(x) > 1e6f || std::abs(y) > 1e6f || std::abs(z) > 1e6f || candela < 0)
        throw std::invalid_argument("--point-light needs coordinates in [-1000000, 1000000] and non-negative candela");
    return {{x, y, z}, candela};
}

game_sa::SpotCone parse_spot_cone(char** values)
{
    const auto [x, y, z, inner, outer] = finite_arguments<5>(values,
        "--spot-cone requires five finite numbers (DX DY DZ INNER_DEG OUTER_DEG)");
    const double length = std::hypot(static_cast<double>(x), static_cast<double>(y), static_cast<double>(z));
    if (length == 0 || inner < 0 || inner >= outer || outer > 90)
        throw std::invalid_argument("--spot-cone needs a nonzero direction and 0 <= INNER_DEG < OUTER_DEG <= 90");

    constexpr double radians_per_degree = std::numbers::pi / 180.0;
    const float inner_cosine = static_cast<float>(std::cos(inner * radians_per_degree));
    const float outer_cosine = outer == 90 ? 0.f : static_cast<float>(std::cos(outer * radians_per_degree));
    if (inner_cosine == outer_cosine)
        throw std::invalid_argument("--spot-cone angles are too close for single-precision rendering");
    return {{static_cast<float>(x / length), static_cast<float>(y / length), static_cast<float>(z / length)},
        inner_cosine, outer_cosine};
}

Options parse_options(int count, char** args)
{
    Options result;
    for (int i = 1; i < count; ++i)
    {
        const std::string_view flag(args[i]);
        if (flag == "--help")
        {
            result.help = true;
            return result;
        }
        if (flag == "--window")
        {
            result.window = true;
            continue;
        }
        if (flag == "--measure-exposure")
        {
            result.measure_exposure = true;
            continue;
        }
        if (flag == "--auto-exposure")
        {
            result.auto_exposure = true;
            continue;
        }
        if (flag == "--sun-shadows")
        {
            result.sun_shadows = true;
            continue;
        }
        if (flag == "--spot-shadows")
        {
            result.spot_shadows = true;
            continue;
        }
        if (flag == "--point-light")
        {
            if (count - i <= 4)
                throw std::invalid_argument("--point-light requires X Y Z CANDELA");
            result.point_light = parse_point_light(args + i + 1);
            i += 4;
            continue;
        }
        if (flag == "--spot-cone")
        {
            if (count - i <= 5)
                throw std::invalid_argument("--spot-cone requires DX DY DZ INNER_DEG OUTER_DEG");
            result.spot_cone = parse_spot_cone(args + i + 1);
            i += 5;
            continue;
        }
        if (flag == "--ibl-reference")
        {
            if (count - i <= 2 || args[i + 1][0] == '\0')
                throw std::invalid_argument("--ibl-reference requires a GGX BRDF table path and luminance in cd/m²");
            result.brdf_lut = args[i + 1];
            const auto [luminance] = finite_arguments<1>(args + i + 2, "--ibl-reference needs finite luminance");
            if (luminance < 0)
                throw std::invalid_argument("--ibl-reference needs non-negative luminance");
            result.ibl_luminance_cd_m2 = luminance;
            i += 2;
            continue;
        }
        if (flag == "--prefilter-sky")
        {
            if (count - i <= 2 || args[i + 1][0] == '\0' || args[i + 2][0] == '\0')
                throw std::invalid_argument("--prefilter-sky requires input and output RGBA16F paths");
            result.prefilter_input = args[i + 1];
            result.prefilter_output = args[i + 2];
            i += 2;
            continue;
        }

        if (flag != "--width" && flag != "--height" && flag != "--hour" && flag != "--time-scale" && flag != "--fps" &&
            flag != "--scene-pack" && flag != "--output" && flag != "--sky-cubemap" && flag != "--point-light-kelvin")
            throw std::invalid_argument("Unknown option: " + std::string(flag));
        if (++i == count)
            throw std::invalid_argument("Missing value for " + std::string(flag));

        const std::string_view value(args[i]);
        if (flag == "--width")
            result.size.width = number(value, 64, 3840, flag);
        else if (flag == "--height")
            result.size.height = number(value, 64, 2160, flag);
        else if (flag == "--hour")
            result.hour = decimal_hour(value);
        else if (flag == "--time-scale")
            result.time_scale = number(value, 0, 3600, flag);
        else if (flag == "--fps")
            result.fps = number(value, 15, 240, flag);
        else if (flag == "--point-light-kelvin")
            result.point_light_kelvin = number(value, game_sa::point_light_min_kelvin, game_sa::point_light_max_kelvin,
                flag);
        else
        {
            if (value.empty())
                throw std::invalid_argument(std::string(flag) + " needs a file path");
            if (flag == "--scene-pack")
                result.scene_pack = args[i];
            else if (flag == "--sky-cubemap")
                result.sky_cubemap = args[i];
            else
                result.output = args[i];
        }
    }
    return result;
}

unsigned simulate_one_second(unsigned frames)
{
    game_sa::FixedStep clock;
    unsigned ticks = 0;
    for (unsigned frame = 0; frame < frames; ++frame)
    {
        constexpr std::chrono::nanoseconds second = std::chrono::seconds(1);
        const auto begin = second * frame / frames;
        const auto end = second * (frame + 1) / frames;
        ticks += clock.advance(end - begin).ticks;
    }
    return ticks;
}
}

int main(int argc, char** argv)
{
    try
    {
        const auto options = parse_options(argc, argv);
        if (options.help)
        {
            std::cout << "Usage: world_pilot [--scene-pack path.gsa] [--fps 15..240] [--hour H] [--time-scale 0..3600]\n"
                "       [--window [--auto-exposure] | --output path.ppm | --sky-cubemap path.rgba16f]\n"
                "       [--sun-shadows] [--measure-exposure]\n"
                "       [--point-light X Y Z CANDELA [--point-light-kelvin K]]\n"
                "       [--spot-cone DX DY DZ INNER_DEG OUTER_DEG [--spot-shadows]]\n"
                "       [--ibl-reference path.rg16f LUMINANCE_CD_M2]\n"
                "       [--width 64..3840 --height 64..2160]\n"
                "       world_pilot --prefilter-sky input.rgba16f output.rgba16f\n"
                "H is a decimal solar hour from 0 up to 24. Time scale 0 freezes the sun.\n"
                "Without a render mode, run a one-second headless scene smoke check.\n";
            return 0;
        }
        if (options.window && !options.output.empty())
            throw std::invalid_argument("Choose either --window or --output");
        if (!options.sky_cubemap.empty() && (options.window || !options.output.empty()))
            throw std::invalid_argument("Choose --sky-cubemap as the render mode");
        if (!options.prefilter_input.empty() && (options.window || !options.output.empty() || !options.sky_cubemap.empty()))
            throw std::invalid_argument("Choose --prefilter-sky as the render mode");
        if (options.measure_exposure && !options.window && options.output.empty())
            throw std::invalid_argument("--measure-exposure requires --window or --output");
        if (options.auto_exposure && !options.window)
            throw std::invalid_argument("--auto-exposure requires --window");
        if (options.sun_shadows && !options.window && options.output.empty())
            throw std::invalid_argument("--sun-shadows requires --window or --output");
        if (options.point_light_kelvin && !options.point_light)
            throw std::invalid_argument("--point-light-kelvin requires --point-light");
        if (options.spot_cone && !options.point_light)
            throw std::invalid_argument("--spot-cone requires --point-light");
        if (options.spot_shadows && (!options.spot_cone || (!options.window && options.output.empty())))
            throw std::invalid_argument("--spot-shadows requires --spot-cone with either --window or --output");
        if (options.spot_shadows && options.spot_cone->outer_cosine <= 0)
            throw std::invalid_argument("--spot-shadows requires an outer half-angle below 90 degrees");
        if (options.point_light && !options.window && options.output.empty())
            throw std::invalid_argument("--point-light requires --window or --output");
        if (!options.brdf_lut.empty() && options.output.empty())
            throw std::invalid_argument("--ibl-reference requires offscreen --output");

#if !defined(GAME_SA_WITH_VULKAN)
        if (!options.output.empty())
            throw std::invalid_argument("--output requires a build with GAME_SA_WITH_VULKAN=ON");
        if (!options.sky_cubemap.empty())
            throw std::invalid_argument("--sky-cubemap requires a build with GAME_SA_WITH_VULKAN=ON");
        if (!options.prefilter_input.empty())
            throw std::invalid_argument("--prefilter-sky requires a build with GAME_SA_WITH_VULKAN=ON");
#else
        if (!options.prefilter_input.empty())
        {
            const auto device = game_sa::prefilter_vulkan_sky_cube(options.prefilter_input, GAME_SA_SHADER_DIRECTORY,
                options.prefilter_output);
            std::cout << "Vulkan " << device << ": wrote " << options.prefilter_output.string() << '\n';
            return 0;
        }
#endif
#if !defined(GAME_SA_WITH_VULKAN_WINDOW)
        if (options.window)
            throw std::invalid_argument("--window requires a build with GAME_SA_WITH_VULKAN_WINDOW=ON");
#endif
        auto scene = options.scene_pack.empty() ? game_sa::make_calibration_scene()
                                                : game_sa::load_scene_pack(options.scene_pack);
        if (options.point_light)
        {
            scene.point_light = *options.point_light;
            if (options.spot_cone)
                scene.point_light.cone = *options.spot_cone;
            if (options.point_light_kelvin)
                scene.point_light.color = game_sa::blackbody_light_color(*options.point_light_kelvin);
        }
#if defined(GAME_SA_WITH_VULKAN_WINDOW)
        if (options.window)
        {
            game_sa::run_pilot_window(scene, options.size, options.hour, options.time_scale,
                GAME_SA_SHADER_DIRECTORY, options.measure_exposure, options.auto_exposure, options.sun_shadows,
                options.spot_shadows);
            return 0;
        }
#endif
        const auto ticks = simulate_one_second(options.fps);
        const auto frame = game_sa::make_camera_frame(scene.camera, options.size,
            options.hour + static_cast<double>(ticks) * options.time_scale / (3600 * game_sa::FixedStep::ticks_per_second));
        std::cout << "World pilot: " << ticks << " fixed simulation ticks at " << options.fps
            << " display frames per second, " << scene.indices.size() / 3 << " triangles, sun elevation sine "
            << frame.sun_direction_and_intensity[1] << '\n';
        const auto solar = game_sa::measure_solar_illuminance(frame);
        std::cout << "Direct solar illuminance at camera height " << solar.direct_normal_lux << " lx normal, "
            << solar.direct_horizontal_lux << " lx horizontal, EV100 " << game_sa::pilot_exposure_ev100 << '\n';
        if (!options.scene_pack.empty())
            std::cout << "Scene pack: " << options.scene_pack.string() << '\n';

#if defined(GAME_SA_WITH_VULKAN)
        if (!options.sky_cubemap.empty())
        {
            const auto device = game_sa::bake_vulkan_sky_cube(frame, GAME_SA_SHADER_DIRECTORY, options.sky_cubemap);
            std::cout << "Vulkan " << device << ": wrote " << options.sky_cubemap.string() << '\n';
        }
        if (!options.output.empty())
        {
            const auto preview = game_sa::render_vulkan_preview(scene, frame, options.size,
                GAME_SA_SHADER_DIRECTORY, options.output, options.measure_exposure, options.sun_shadows,
                options.spot_shadows, {options.brdf_lut, options.ibl_luminance_cd_m2});
            std::cout << "Vulkan " << preview.device << ": wrote " << options.output.string() << '\n';
            if (const auto& exposure = preview.exposure)
                std::cout << *exposure;
        }
#endif
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "world_pilot: " << error.what() << '\n';
        return 1;
    }
}
