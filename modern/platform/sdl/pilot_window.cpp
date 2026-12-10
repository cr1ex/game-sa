// SPDX-License-Identifier: GPL-3.0-or-later
#include "platform/sdl/pilot_window.hpp"

#include "core/fixed_step.hpp"
#include "rhi/vulkan/window_renderer.hpp"

#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <SDL3/SDL_vulkan.h>

#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace game_sa
{
namespace
{
std::runtime_error sdl_error(const char* operation)
{
    return std::runtime_error(std::string(operation) + " failed: " + SDL_GetError());
}

class VideoSession
{
public:
    VideoSession()
    {
        SDL_SetMainReady();
        if (!SDL_Init(SDL_INIT_VIDEO))
            throw sdl_error("SDL_Init");
    }

    ~VideoSession() { SDL_Quit(); }
    VideoSession(const VideoSession&) = delete;
    VideoSession& operator=(const VideoSession&) = delete;
};
}

void run_pilot_window(const Scene& scene, RenderSize size, double initial_hour, unsigned time_scale,
    const std::filesystem::path& shader_directory, bool measure_exposure, bool auto_exposure, bool sun_shadows,
    bool spot_shadows)
{
    const VideoSession video;
    const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window{
        SDL_CreateWindow("game-sa world pilot", static_cast<int>(size.width), static_cast<int>(size.height),
            SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY),
        SDL_DestroyWindow};
    if (!window)
        throw sdl_error("SDL_CreateWindow");

    Uint32 extension_count = 0;
    const auto extensions = SDL_Vulkan_GetInstanceExtensions(&extension_count);
    if (!extensions)
        throw sdl_error("SDL_Vulkan_GetInstanceExtensions");
    VulkanWindowRenderer renderer(scene, shader_directory, {extensions, extension_count}, [&](VkInstance instance) {
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        if (!SDL_Vulkan_CreateSurface(window.get(), instance, nullptr, &surface))
            throw sdl_error("SDL_Vulkan_CreateSurface");
        return surface;
    }, measure_exposure, auto_exposure, sun_shadows, spot_shadows);
    std::cout << "Vulkan " << renderer.device_name() << " (SDL3 " << SDL_GetCurrentVideoDriver() << ")\n" << std::flush;

    using Clock = std::chrono::steady_clock;
    FixedStep simulation;
    std::uint64_t ticks = 0;
    auto last_frame = Clock::now();
    std::chrono::nanoseconds visible_time{};
    std::uint32_t shown_generation = 0;
    for (;;)
    {
        SDL_Event event{};
        while (SDL_PollEvent(&event))
        {
            if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED ||
                (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE))
                return;
        }

        int width = 0;
        int height = 0;
        if (!SDL_GetWindowSizeInPixels(window.get(), &width, &height))
            throw sdl_error("SDL_GetWindowSizeInPixels");

        const auto now = Clock::now();
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(now - last_frame);
        last_frame = now;
        if ((SDL_GetWindowFlags(window.get()) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN)) || width <= 0 || height <= 0)
        {
            SDL_Delay(25);
            continue;
        }

        const auto step = simulation.advance(elapsed);
        visible_time += elapsed;
        ticks += step.ticks;
        const auto hour = initial_hour + (static_cast<double>(ticks) + step.interpolation) * time_scale /
            (3600 * FixedStep::ticks_per_second);
        const auto frame = renderer.draw(scene.camera,
            {static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height)}, hour, visible_time);
        if (frame.exposure)
            std::cout << *frame.exposure << std::flush;
        if (frame.presented)
        {
            const auto generation = renderer.swapchain_generation();
            if (generation != shown_generation)
            {
                std::cout << "Presented swapchain " << generation << " for drawable " << width << " x " << height
                    << '\n' << std::flush;
                shown_generation = generation;
            }
        }
        else
            SDL_Delay(5);
    }
}
}
