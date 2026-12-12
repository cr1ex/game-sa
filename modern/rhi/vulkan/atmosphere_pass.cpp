// SPDX-License-Identifier: GPL-3.0-or-later
#include "rhi/vulkan/atmosphere_pass.hpp"

#include "environment/atmosphere.hpp"
#include "environment/atmosphere_constants.h"
#include "rhi/vulkan/common.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace game_sa::vulkan
{
namespace
{
constexpr VkFormat lookup_format = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr VkExtent2D transmittance_size{TransmittanceLut::columns, TransmittanceLut::rows};
constexpr VkExtent2D multi_scatter_size{GAME_SA_MULTI_SCATTER_SIZE, GAME_SA_MULTI_SCATTER_SIZE};
constexpr VkExtent2D sky_view_size{GAME_SA_SKY_VIEW_WIDTH, GAME_SA_SKY_VIEW_HEIGHT};
constexpr VkExtent2D irradiance_size{GAME_SA_SKY_SH_COEFFICIENTS, 1};
constexpr auto frame_stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
static_assert(GAME_SA_SKY_VIEW_HEIGHT % 2 == 0);

struct ShaderModules
{
    VkDevice device;
    std::array<VkShaderModule, 6> handles{};

    ~ShaderModules()
    {
        for (auto handle : handles)
            vkDestroyShaderModule(device, handle, nullptr);
    }
};

struct CubeFace
{
    Vec3 forward;
    Vec3 right;
    Vec3 up;
};

constexpr std::array<CubeFace, sky_cube_layers> cube_faces{{
    {{1, 0, 0}, {0, 0, -1}, {0, 1, 0}},
    {{-1, 0, 0}, {0, 0, 1}, {0, 1, 0}},
    {{0, 1, 0}, {1, 0, 0}, {0, 0, -1}},
    {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}},
    {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}},
    {{0, 0, -1}, {-1, 0, 0}, {0, 1, 0}},
}};

// Transmittance channels are finite and in [0, 1]. Keep binary16 subnormals at the horizon.
std::uint16_t pack_transmission(float value)
{
    int exponent = 0;
    const float fraction = std::frexp(value, &exponent);
    if (value < 0x1p-14f)
        return static_cast<std::uint16_t>(std::lround(std::ldexp(value, 24)));
    const auto significand = std::lround(std::ldexp(fraction, 11));
    return static_cast<std::uint16_t>(((exponent + 14) * 1024) + significand - 1024);
}

void transition(VkCommandBuffer command, const VkImageMemoryBarrier2& barrier)
{
    auto dependency = structure<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(command, &dependency);
}
}

AtmospherePass::~AtmospherePass()
{
    vkDestroyPipeline(device_, cube_pipeline_, nullptr);
    vkDestroyPipeline(device_, background_pipeline_, nullptr);
    vkDestroyPipeline(device_, irradiance_pipeline_, nullptr);
    vkDestroyPipeline(device_, sky_view_pipeline_, nullptr);
    vkDestroyPipeline(device_, multi_scatter_pipeline_, nullptr);
    vkDestroyPipelineLayout(device_, layout_, nullptr);
    vkDestroyDescriptorPool(device_, pool_, nullptr);
    vkDestroyDescriptorSetLayout(device_, descriptor_layout_, nullptr);
    vkDestroySampler(device_, sampler_, nullptr);
    for (const auto face : cube_faces_)
        vkDestroyImageView(device_, face, nullptr);
    destroy_image(device_, sky_cube_);
    destroy_image(device_, irradiance_);
    destroy_image(device_, sky_view_);
    destroy_image(device_, multi_scatter_);
    destroy_image(device_, transmittance_);
    destroy_buffer(device_, staging_);
}

void AtmospherePass::create(VkPhysicalDevice physical, const std::filesystem::path& shader_directory,
    VkFormat scene_color, VkFormat scene_depth, VkImageView brdf_lut, bool bake_cube)
{
    constexpr auto raster_lookup_usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    create_image(physical, device_, transmittance_, transmittance_size, lookup_format,
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    create_image(physical, device_, multi_scatter_, multi_scatter_size, lookup_format, raster_lookup_usage,
        VK_IMAGE_ASPECT_COLOR_BIT);
    create_image(physical, device_, sky_view_, sky_view_size, lookup_format, raster_lookup_usage, VK_IMAGE_ASPECT_COLOR_BIT);
    create_image(physical, device_, irradiance_, irradiance_size, lookup_format, raster_lookup_usage, VK_IMAGE_ASPECT_COLOR_BIT);

    using PackedTexel = std::array<std::uint16_t, 4>;
    std::vector<PackedTexel> packed;
    packed.reserve(TransmittanceLut::columns * TransmittanceLut::rows);
    for (const auto& row : clear_atmosphere_lut().texels())
    {
        for (const auto& texel : row)
            packed.push_back({pack_transmission(texel[0]), pack_transmission(texel[1]),
                pack_transmission(texel[2]), pack_transmission(1)});
    }
    const auto bytes = packed.size() * sizeof(PackedTexel);
    create_host_buffer(physical, device_, staging_, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    upload_bytes(device_, staging_, packed.data(), bytes);
    create_descriptors(brdf_lut);

    const VkPushConstantRange constants{frame_stages, 0, sizeof(FrameConstants)};
    auto layout = structure<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &descriptor_layout_;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &constants;
    check(vkCreatePipelineLayout(device_, &layout, nullptr, &layout_), "vkCreatePipelineLayout (sky)");

    ShaderModules shaders{device_};
    shaders.handles[0] = load_shader(device_, shader_directory / "sky.vert.spv");
    shaders.handles[1] = load_shader(device_, shader_directory / "sky-view.frag.spv");
    shaders.handles[2] = load_shader(device_, shader_directory / "sky-irradiance.frag.spv");
    shaders.handles[3] = load_shader(device_, shader_directory / "sky-background.frag.spv");
    shaders.handles[4] = load_shader(device_, shader_directory / "sky-multiple.frag.spv");
    multi_scatter_pipeline_ = create_fullscreen_pipeline(device_, shaders.handles[0], shaders.handles[4],
        "PSMultipleScatter", layout_, lookup_format);
    sky_view_pipeline_ = create_fullscreen_pipeline(device_, shaders.handles[0], shaders.handles[1],
        "PSSkyView", layout_, lookup_format);
    irradiance_pipeline_ = create_fullscreen_pipeline(device_, shaders.handles[0], shaders.handles[2],
        "PSIrradiance", layout_, lookup_format);
    background_pipeline_ = create_fullscreen_pipeline(device_, shaders.handles[0], shaders.handles[3],
        "PSBackground", layout_, scene_color, scene_depth);
    if (bake_cube)
    {
        create_image(physical, device_, sky_cube_, sky_cube_extent, lookup_format,
            raster_lookup_usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT, true);
        for (std::uint32_t index = 0; index < sky_cube_layers; ++index)
            cube_faces_[index] = create_image_view(device_, sky_cube_.image, lookup_format, VK_IMAGE_VIEW_TYPE_2D,
                VK_IMAGE_ASPECT_COLOR_BIT, index, 1);
        shaders.handles[5] = load_shader(device_, shader_directory / "sky-cube.frag.spv");
        cube_pipeline_ = create_fullscreen_pipeline(device_, shaders.handles[0], shaders.handles[5],
            "PSCube", layout_, lookup_format);
    }
}

void AtmospherePass::create_descriptors(VkImageView brdf_lut)
{
    auto info = structure<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
    info.magFilter = VK_FILTER_LINEAR;
    info.minFilter = VK_FILTER_LINEAR;
    info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    check(vkCreateSampler(device_, &info, nullptr, &sampler_), "vkCreateSampler (sky)");

    constexpr auto fragment_stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    constexpr std::array<VkDescriptorSetLayoutBinding, 6> bindings{{
        {0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, fragment_stage, nullptr},
        {1, VK_DESCRIPTOR_TYPE_SAMPLER, 1, fragment_stage, nullptr},
        {2, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, fragment_stage, nullptr},
        {3, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, fragment_stage, nullptr},
        {4, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, fragment_stage, nullptr},
        {5, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, fragment_stage, nullptr},
    }};
    auto layout = structure<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    layout.bindingCount = static_cast<std::uint32_t>(bindings.size());
    layout.pBindings = bindings.data();
    check(vkCreateDescriptorSetLayout(device_, &layout, nullptr, &descriptor_layout_), "vkCreateDescriptorSetLayout (sky)");

    const std::array<VkDescriptorPoolSize, 2> sizes{{
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 5}, {VK_DESCRIPTOR_TYPE_SAMPLER, 1},
    }};
    auto pool = structure<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    pool.maxSets = 1;
    pool.poolSizeCount = static_cast<std::uint32_t>(sizes.size());
    pool.pPoolSizes = sizes.data();
    check(vkCreateDescriptorPool(device_, &pool, nullptr, &pool_), "vkCreateDescriptorPool (sky)");
    auto allocation = structure<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    allocation.descriptorPool = pool_;
    allocation.descriptorSetCount = 1;
    allocation.pSetLayouts = &descriptor_layout_;
    check(vkAllocateDescriptorSets(device_, &allocation, &descriptors_), "vkAllocateDescriptorSets (sky)");

    constexpr auto read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const std::array<VkDescriptorImageInfo, bindings.size()> images{{
        {VK_NULL_HANDLE, transmittance_.view, read},
        {sampler_, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED},
        {VK_NULL_HANDLE, sky_view_.view, read},
        {VK_NULL_HANDLE, irradiance_.view, read},
        {VK_NULL_HANDLE, multi_scatter_.view, read},
        // The shader only samples this slot when the reference environment is enabled.
        {VK_NULL_HANDLE, brdf_lut ? brdf_lut : transmittance_.view, read},
    }};
    std::array<VkWriteDescriptorSet, bindings.size()> writes{};
    for (std::size_t i = 0; i < bindings.size(); ++i)
    {
        writes[i] = structure<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        writes[i].dstSet = descriptors_;
        writes[i].dstBinding = bindings[i].binding;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = bindings[i].descriptorType;
        writes[i].pImageInfo = &images[i];
    }
    vkUpdateDescriptorSets(device_, static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
}

void AtmospherePass::record_upload(VkCommandBuffer command) const
{
    record_sampled_color_upload(command, staging_, transmittance_, transmittance_size);
    record_lookup(command, multi_scatter_, multi_scatter_size, multi_scatter_pipeline_, FrameConstants{});
}

void AtmospherePass::draw(VkCommandBuffer command, VkPipeline pipeline, const FrameConstants& frame) const
{
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &descriptors_, 0, nullptr);
    vkCmdPushConstants(command, layout_, frame_stages, 0, sizeof(frame), &frame);
    vkCmdDraw(command, 3, 1, 0, 0);
}

void AtmospherePass::record_lookup(VkCommandBuffer command, const Image& image, VkExtent2D extent,
    VkPipeline pipeline, const FrameConstants& frame) const
{
    transition(command, image_transition(image.image, VK_IMAGE_ASPECT_COLOR_BIT,
        lookups_ready_ ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        lookups_ready_ ? VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_2_NONE,
        lookups_ready_ ? VK_ACCESS_2_SHADER_SAMPLED_READ_BIT : VK_ACCESS_2_NONE,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT));
    auto color = structure<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    color.imageView = image.view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    auto scope = structure<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
    scope.renderArea = {{0, 0}, extent};
    scope.layerCount = 1;
    scope.colorAttachmentCount = 1;
    scope.pColorAttachments = &color;
    vkCmdBeginRendering(command, &scope);
    set_render_area(command, scope.renderArea);
    draw(command, pipeline, frame);
    vkCmdEndRendering(command);
    transition(command, image_transition(image.image, VK_IMAGE_ASPECT_COLOR_BIT,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT));
}

void AtmospherePass::record_lookup_updates(VkCommandBuffer command, const FrameConstants& frame)
{
    const float height_m = std::clamp(frame.eye_and_near[1], 0.f, static_cast<float>(GAME_SA_ATMOSPHERE_HEIGHT));
    const float sun_up = frame.sun_direction_and_intensity[1];
    if (lookups_ready_ && std::abs(height_m - last_height_m_) < 2.f && std::abs(sun_up - last_sun_up_) < 0.0005f)
        return;
    record_lookup(command, sky_view_, sky_view_size, sky_view_pipeline_, frame);
    record_lookup(command, irradiance_, irradiance_size, irradiance_pipeline_, frame);
    last_height_m_ = height_m;
    last_sun_up_ = sun_up;
    lookups_ready_ = true;
}

void AtmospherePass::record_background(VkCommandBuffer command, const FrameConstants& frame) const
{
    draw(command, background_pipeline_, frame);
}

void AtmospherePass::record_cube(VkCommandBuffer command, const FrameConstants& frame, const Buffer& readback) const
{
    auto to_attachment = image_transition(sky_cube_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    to_attachment.subresourceRange.layerCount = sky_cube_layers;
    transition(command, to_attachment);

    auto color = structure<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    auto scope = structure<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
    scope.renderArea = {{0, 0}, sky_cube_extent};
    scope.layerCount = 1;
    scope.colorAttachmentCount = 1;
    scope.pColorAttachments = &color;
    for (std::uint32_t index = 0; index < sky_cube_layers; ++index)
    {
        const auto& basis = cube_faces[index];
        auto face_frame = frame;
        face_frame.forward = {basis.forward.x, basis.forward.y, basis.forward.z, 0};
        face_frame.right_and_inverse_aspect = {basis.right.x, basis.right.y, basis.right.z, 1};
        face_frame.up_and_projection_scale = {basis.up.x, basis.up.y, basis.up.z, 1};
        color.imageView = cube_faces_[index];
        vkCmdBeginRendering(command, &scope);
        set_render_area(command, scope.renderArea);
        draw(command, cube_pipeline_, face_frame);
        vkCmdEndRendering(command);
    }
    record_color_readback(command, sky_cube_, readback, sky_cube_extent, sky_cube_layers);
    auto to_shader = image_transition(sky_cube_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    to_shader.subresourceRange.layerCount = sky_cube_layers;
    transition(command, to_shader);
}
}
