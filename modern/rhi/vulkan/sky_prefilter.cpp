// SPDX-License-Identifier: GPL-3.0-or-later
#include "rhi/vulkan/sky_prefilter.hpp"

#include "rhi/vulkan/common.hpp"

namespace game_sa::vulkan
{
namespace
{
constexpr auto attachment_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
constexpr auto fragment_stage = VK_SHADER_STAGE_FRAGMENT_BIT;

struct FaceConstants
{
    std::array<float, 4> forward_and_roughness;
    std::array<float, 4> right;
    std::array<float, 4> up;
};

static_assert(sizeof(FaceConstants) == 48);
}

SkyPrefilterPass::~SkyPrefilterPass()
{
    vkDestroyPipeline(device_, pipeline_, nullptr);
    vkDestroyPipelineLayout(device_, layout_, nullptr);
    vkDestroyDescriptorPool(device_, pool_, nullptr);
    vkDestroyDescriptorSetLayout(device_, descriptors_layout_, nullptr);
    vkDestroySampler(device_, sampler_, nullptr);
    for (const auto& mip : faces_)
        for (const auto face : mip)
            vkDestroyImageView(device_, face, nullptr);
    destroy_image(device_, cube_);
    destroy_buffer(device_, staging_);
}

void SkyPrefilterPass::create(VkPhysicalDevice physical, VkShaderModule vertex, VkShaderModule fragment,
    std::span<const std::uint16_t> base)
{
    if (base.size_bytes() != sky_mip_bytes(0))
        throw std::invalid_argument("Unexpected HDR sky base level size");

    constexpr auto usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    create_image(physical, device_, cube_, sky_cube_extent, sky_cube_format, usage, VK_IMAGE_ASPECT_COLOR_BIT,
        true, sky_cube_levels);
    for (std::uint32_t level = 1; level < sky_cube_levels; ++level)
        for (std::uint32_t face = 0; face < sky_cube_layers; ++face)
            faces_[level - 1][face] = create_image_view(device_, cube_.image, sky_cube_format, VK_IMAGE_VIEW_TYPE_2D,
                VK_IMAGE_ASPECT_COLOR_BIT, face, 1, level);

    create_host_buffer(physical, device_, staging_, base.size_bytes(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    upload_bytes(device_, staging_, base.data(), base.size_bytes());
    create_descriptors();

    const VkPushConstantRange constants{fragment_stage, 0, sizeof(FaceConstants)};
    auto layout = structure<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &descriptors_layout_;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &constants;
    check(vkCreatePipelineLayout(device_, &layout, nullptr, &layout_), "vkCreatePipelineLayout (sky prefilter)");
    pipeline_ = create_fullscreen_pipeline(device_, vertex, fragment, "PSPrefilter", layout_, sky_cube_format);
}

void SkyPrefilterPass::create_descriptors()
{
    auto sampler = structure<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
    sampler.magFilter = VK_FILTER_LINEAR;
    sampler.minFilter = VK_FILTER_LINEAR;
    sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sampler.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    check(vkCreateSampler(device_, &sampler, nullptr, &sampler_), "vkCreateSampler (sky prefilter)");

    const std::array<VkDescriptorSetLayoutBinding, 2> bindings{{
        {0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, fragment_stage, nullptr},
        {1, VK_DESCRIPTOR_TYPE_SAMPLER, 1, fragment_stage, &sampler_},
    }};
    auto layout = structure<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    layout.bindingCount = static_cast<std::uint32_t>(bindings.size());
    layout.pBindings = bindings.data();
    check(vkCreateDescriptorSetLayout(device_, &layout, nullptr, &descriptors_layout_),
        "vkCreateDescriptorSetLayout (sky prefilter)");
    constexpr std::array<VkDescriptorPoolSize, 2> sizes{{
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1}, {VK_DESCRIPTOR_TYPE_SAMPLER, 1},
    }};
    auto pool = structure<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    pool.maxSets = 1;
    pool.poolSizeCount = static_cast<std::uint32_t>(sizes.size());
    pool.pPoolSizes = sizes.data();
    check(vkCreateDescriptorPool(device_, &pool, nullptr, &pool_), "vkCreateDescriptorPool (sky prefilter)");
    auto allocation = structure<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    allocation.descriptorPool = pool_;
    allocation.descriptorSetCount = 1;
    allocation.pSetLayouts = &descriptors_layout_;
    check(vkAllocateDescriptorSets(device_, &allocation, &descriptors_), "vkAllocateDescriptorSets (sky prefilter)");

    // The default cube view covers mip 0 only. Higher mips are written through separate attachment views.
    const VkDescriptorImageInfo source{VK_NULL_HANDLE, cube_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    auto write = structure<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
    write.dstSet = descriptors_;
    write.dstBinding = bindings[0].binding;
    write.descriptorCount = 1;
    write.descriptorType = bindings[0].descriptorType;
    write.pImageInfo = &source;
    vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
}

void SkyPrefilterPass::record(VkCommandBuffer command, const Buffer& readback) const
{
    record_sampled_color_upload(command, staging_, cube_, sky_cube_extent, sky_cube_layers);
    auto to_attachment = image_transition(cube_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
        attachment_layout, VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    to_attachment.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 1, sky_cube_levels - 1, 0, sky_cube_layers};
    auto dependency = structure<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &to_attachment;
    vkCmdPipelineBarrier2(command, &dependency);

    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &descriptors_, 0, nullptr);
    auto color = structure<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    color.imageLayout = attachment_layout;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    auto scope = structure<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
    scope.layerCount = 1;
    scope.colorAttachmentCount = 1;
    scope.pColorAttachments = &color;
    for (std::uint32_t level = 1; level < sky_cube_levels; ++level)
    {
        const auto extent = sky_mip_extent(level);
        const float roughness = static_cast<float>(level) / (sky_cube_levels - 1);
        scope.renderArea = {{0, 0}, extent};
        for (std::uint32_t face = 0; face < sky_cube_layers; ++face)
        {
            const auto& [forward, right, up] = sky_cube_faces[face];
            const FaceConstants constants{
                {forward.x, forward.y, forward.z, roughness}, {right.x, right.y, right.z, 0}, {up.x, up.y, up.z, 0},
            };
            color.imageView = faces_[level - 1][face];
            vkCmdBeginRendering(command, &scope);
            set_render_area(command, scope.renderArea);
            vkCmdPushConstants(command, layout_, fragment_stage, 0, sizeof(constants), &constants);
            vkCmdDraw(command, 3, 1, 0, 0);
            vkCmdEndRendering(command);
        }
        record_color_readback(command, cube_, readback, extent, sky_cube_layers, level,
            sky_mip_offset(level) - sky_mip_bytes(0));
    }
}
}
