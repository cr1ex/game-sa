// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "render/scene.hpp"
#include "rhi/vulkan/resources.hpp"

#include <array>
#include <filesystem>

namespace game_sa::vulkan
{
// An odd extent puts each face's axis at the center of a texel.
inline constexpr VkExtent2D sky_cube_extent{65, 65};
inline constexpr std::uint32_t sky_cube_layers = 6;

class AtmospherePass
{
public:
    explicit AtmospherePass(VkDevice device) : device_(device) {}
    AtmospherePass(const AtmospherePass&) = delete;
    AtmospherePass& operator=(const AtmospherePass&) = delete;
    ~AtmospherePass();

    void create(VkPhysicalDevice physical, const std::filesystem::path& shader_directory,
        VkFormat scene_color, VkFormat scene_depth, VkImageView brdf_lut, bool bake_cube = false);
    VkDescriptorSetLayout descriptor_layout() const { return descriptor_layout_; }
    VkDescriptorSet descriptors() const { return descriptors_; }

    void record_upload(VkCommandBuffer command) const;
    void release_upload() { destroy_buffer(device_, staging_); }
    void record_lookup_updates(VkCommandBuffer command, const FrameConstants& frame);
    void record_background(VkCommandBuffer command, const FrameConstants& frame) const;
    void record_cube(VkCommandBuffer command, const FrameConstants& frame, const Buffer& readback) const;

private:
    void create_descriptors(VkImageView brdf_lut);
    void record_lookup(VkCommandBuffer command, const Image& image, VkExtent2D extent,
        VkPipeline pipeline, const FrameConstants& frame) const;
    void draw(VkCommandBuffer command, VkPipeline pipeline, const FrameConstants& frame) const;

    VkDevice device_;
    Buffer staging_;
    Image transmittance_;
    Image multi_scatter_;
    Image sky_view_;
    Image irradiance_;
    Image sky_cube_;
    std::array<VkImageView, sky_cube_layers> cube_faces_{};
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout descriptor_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet descriptors_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline multi_scatter_pipeline_ = VK_NULL_HANDLE;
    VkPipeline sky_view_pipeline_ = VK_NULL_HANDLE;
    VkPipeline irradiance_pipeline_ = VK_NULL_HANDLE;
    VkPipeline background_pipeline_ = VK_NULL_HANDLE;
    VkPipeline cube_pipeline_ = VK_NULL_HANDLE;
    bool lookups_ready_ = false;
    float last_height_m_ = 0;
    float last_sun_up_ = 0;
};
}
