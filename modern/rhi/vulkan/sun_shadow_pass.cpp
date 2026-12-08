// SPDX-License-Identifier: GPL-3.0-or-later
#include "rhi/vulkan/sun_shadow_pass.hpp"
#include "rhi/vulkan/common.hpp"

#include <array>

namespace game_sa::vulkan
{
namespace
{
constexpr std::uint32_t tile_size = GAME_SA_SUN_SHADOW_TILE_SIZE;
constexpr VkExtent2D extent{GAME_SA_SUN_SHADOW_CASCADES * tile_size, tile_size};
constexpr auto depth_stages = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
constexpr auto read_layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
}

SunShadowPass::~SunShadowPass()
{
    vkDestroyPipeline(device_, pipeline_, nullptr);
    vkDestroyShaderModule(device_, vertex_shader_, nullptr);
    vkDestroyPipelineLayout(device_, layout_, nullptr);
    vkDestroyDescriptorPool(device_, pool_, nullptr);
    vkDestroyDescriptorSetLayout(device_, set_layout_, nullptr);
    destroy_buffer(device_, projection_buffer_);
    destroy_image(device_, depth_);
}

void SunShadowPass::create(VkPhysicalDevice physical, VkFormat depth_format, const Scene& scene,
    const std::filesystem::path& shader_directory)
{
    bounds_ = scene_bounds(scene);
    create_image(physical, device_, depth_, extent, depth_format,
        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    create_host_buffer(physical, device_, projection_buffer_, sizeof(SunShadowCascades), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    const SunShadowCascades initial{};
    upload_bytes(device_, projection_buffer_, &initial, sizeof(initial));

    constexpr std::array bindings{
        VkDescriptorSetLayoutBinding{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        VkDescriptorSetLayoutBinding{1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
    };
    auto set_info = structure<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    set_info.bindingCount = static_cast<std::uint32_t>(bindings.size());
    set_info.pBindings = bindings.data();
    check(vkCreateDescriptorSetLayout(device_, &set_info, nullptr, &set_layout_), "vkCreateDescriptorSetLayout (shadow)");

    constexpr std::array sizes{
        VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1},
        VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1},
    };
    auto pool_info = structure<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    pool_info.maxSets = 1;
    pool_info.poolSizeCount = static_cast<std::uint32_t>(sizes.size());
    pool_info.pPoolSizes = sizes.data();
    check(vkCreateDescriptorPool(device_, &pool_info, nullptr, &pool_), "vkCreateDescriptorPool (shadow)");
    auto allocation = structure<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    allocation.descriptorPool = pool_;
    allocation.descriptorSetCount = 1;
    allocation.pSetLayouts = &set_layout_;
    check(vkAllocateDescriptorSets(device_, &allocation, &descriptors_), "vkAllocateDescriptorSets (shadow)");

    const VkDescriptorBufferInfo uniform{projection_buffer_.handle, 0, sizeof(SunShadowCascades)};
    const VkDescriptorImageInfo image{VK_NULL_HANDLE, depth_.view, read_layout};
    std::array writes{
        structure<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET),
        structure<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET),
    };
    writes[0].dstSet = descriptors_;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    writes[0].pBufferInfo = &uniform;
    writes[1].dstSet = descriptors_;
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    writes[1].pImageInfo = &image;
    vkUpdateDescriptorSets(device_, static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);

    constexpr VkPushConstantRange constants{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(SunShadowProjection)};
    auto layout_info = structure<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    layout_info.pushConstantRangeCount = 1;
    layout_info.pPushConstantRanges = &constants;
    check(vkCreatePipelineLayout(device_, &layout_info, nullptr, &layout_), "vkCreatePipelineLayout (shadow)");
    vertex_shader_ = load_shader(device_, shader_directory / "sun-shadow.vert.spv");
    pipeline_ = create_mesh_pipeline(device_, vertex_shader_, VK_NULL_HANDLE, nullptr, layout_,
        VK_FORMAT_UNDEFINED, depth_format);
}

void SunShadowPass::record(VkCommandBuffer command, VkBuffer vertices, VkBuffer indices, std::uint32_t index_count,
    const FrameConstants& frame)
{
    const bool lit = has_direct_sunlight(frame);
    if (lit)
    {
        const auto next = make_sun_shadow_cascades(bounds_, frame);
        if (cascades_ == next)
            return;
        // The renderer has retired the preceding frame before updating this uniform.
        upload_bytes(device_, projection_buffer_, &next, sizeof(next));
        cascades_ = next;
    }
    else if (depth_ready_)
        return;

    constexpr auto attachment_layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    const auto to_depth = image_transition(depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT,
        depth_ready_ ? read_layout : VK_IMAGE_LAYOUT_UNDEFINED, attachment_layout,
        depth_ready_ ? VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_2_NONE,
        depth_ready_ ? VK_ACCESS_2_SHADER_SAMPLED_READ_BIT : VK_ACCESS_2_NONE, depth_stages,
        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    auto dependency = structure<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &to_depth;
    vkCmdPipelineBarrier2(command, &dependency);

    auto depth = structure<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    depth.imageView = depth_.view;
    depth.imageLayout = attachment_layout;
    depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    depth.clearValue.depthStencil = {0, 0};
    auto scope = structure<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
    scope.renderArea = {{0, 0}, extent};
    scope.layerCount = 1;
    scope.pDepthAttachment = &depth;
    vkCmdBeginRendering(command, &scope);
    if (lit)
    {
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
        constexpr VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(command, 0, 1, &vertices, &offset);
        vkCmdBindIndexBuffer(command, indices, 0, VK_INDEX_TYPE_UINT32);
        for (std::uint32_t cascade = 0; cascade < cascades_->projections.size(); ++cascade)
        {
            const VkRect2D tile{{static_cast<std::int32_t>(cascade * tile_size), 0}, {tile_size, tile_size}};
            set_render_area(command, tile);
            const auto& projection = cascades_->projections[cascade];
            vkCmdPushConstants(command, layout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(projection), &projection);
            vkCmdDrawIndexed(command, index_count, 1, 0, 0, 0);
        }
    }
    vkCmdEndRendering(command);

    const auto to_sample = image_transition(depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT, attachment_layout, read_layout,
        depth_stages, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
        VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    dependency.pImageMemoryBarriers = &to_sample;
    vkCmdPipelineBarrier2(command, &dependency);
    depth_ready_ = true;
}
}
