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

#include <charconv>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace
{
struct Options
{
    game_sa::RenderSize size{960, 540};
    unsigned hour = 12;
    unsigned fps = 60;
    std::filesystem::path scene_pack;
    std::filesystem::path output;
    bool window = false;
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

        if (flag != "--width" && flag != "--height" && flag != "--hour" && flag != "--fps" &&
            flag != "--scene-pack" && flag != "--output")
            throw std::invalid_argument("Unknown option: " + std::string(flag));
        if (++i == count)
            throw std::invalid_argument("Missing value for " + std::string(flag));

        const std::string_view value(args[i]);
        if (flag == "--width")
            result.size.width = number(value, 64, 3840, flag);
        else if (flag == "--height")
            result.size.height = number(value, 64, 2160, flag);
        else if (flag == "--hour")
            result.hour = number(value, 0, 23, flag);
        else if (flag == "--fps")
            result.fps = number(value, 15, 240, flag);
        else
        {
            if (value.empty())
                throw std::invalid_argument(std::string(flag) + " needs a file path");
            if (flag == "--scene-pack")
                result.scene_pack = args[i];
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
            std::cout << "Usage: world_pilot [--scene-pack path.gsa] [--fps 15..240] [--hour 0..23]\n"
                "       [--window | --output path.ppm] [--width 64..3840 --height 64..2160]\n"
                "Without --window or --output, run a one-second headless scene smoke check.\n";
            return 0;
        }
        if (options.window && !options.output.empty())
            throw std::invalid_argument("Choose either --window or --output");

#if !defined(GAME_SA_WITH_VULKAN)
        if (!options.output.empty())
            throw std::invalid_argument("--output requires a build with GAME_SA_WITH_VULKAN=ON");
#endif
#if !defined(GAME_SA_WITH_VULKAN_WINDOW)
        if (options.window)
            throw std::invalid_argument("--window requires a build with GAME_SA_WITH_VULKAN_WINDOW=ON");
#endif
        const auto scene = options.scene_pack.empty() ? game_sa::make_calibration_scene()
                                                     : game_sa::load_scene_pack(options.scene_pack);
#if defined(GAME_SA_WITH_VULKAN_WINDOW)
        if (options.window)
        {
            game_sa::run_pilot_window(scene, options.size, options.hour, GAME_SA_SHADER_DIRECTORY);
            return 0;
        }
#endif
        const auto ticks = simulate_one_second(options.fps);
        const auto frame = game_sa::make_camera_frame(scene.camera, options.size,
            options.hour + static_cast<double>(ticks) / (3600 * game_sa::FixedStep::ticks_per_second));
        std::cout << "World pilot: " << ticks << " fixed simulation ticks at " << options.fps
            << " display frames per second, " << scene.indices.size() / 3 << " triangles, sun elevation sine "
            << frame.sun_direction_and_intensity[1] << '\n';
        if (!options.scene_pack.empty())
            std::cout << "Scene pack: " << options.scene_pack.string() << '\n';

#if defined(GAME_SA_WITH_VULKAN)
        if (!options.output.empty())
        {
            const auto device = game_sa::render_vulkan_preview(scene, frame, options.size,
                GAME_SA_SHADER_DIRECTORY, options.output);
            std::cout << "Vulkan " << device << ": wrote " << options.output.string() << '\n';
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
