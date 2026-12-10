// SPDX-License-Identifier: GPL-3.0-or-later
#include "rhi/vulkan/spot_shadow_pass.hpp"
#include "rhi/vulkan/common.hpp"

namespace game_sa::vulkan
{
namespace
{
constexpr VkExtent2D extent{1024, 1024};
}

SpotShadowPass::~SpotShadowPass()
{
    vkDestroyPipeline(device_, pipeline_, nullptr);
    vkDestroyShaderModule(device_, vertex_shader_, nullptr);
    vkDestroyPipelineLayout(device_, layout_, nullptr);
    destroy_image(device_, depth_);
}

void SpotShadowPass::create(VkPhysicalDevice physical, VkFormat depth_format, const PointLight& light,
    const std::filesystem::path& shader_directory)
{
    projection_ = make_spot_shadow_projection(light);
    create_image(physical, device_, depth_, extent, depth_format,
        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);

    constexpr VkPushConstantRange constants{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(SpotShadowProjection)};
    auto layout = structure<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &constants;
    check(vkCreatePipelineLayout(device_, &layout, nullptr, &layout_), "vkCreatePipelineLayout (spot shadow)");
    vertex_shader_ = load_shader(device_, shader_directory / "spot-shadow.vert.spv");
    pipeline_ = create_mesh_pipeline(device_, vertex_shader_, VK_NULL_HANDLE, nullptr, layout_,
        VK_FORMAT_UNDEFINED, depth_format);
}

void SpotShadowPass::record(VkCommandBuffer command, VkBuffer vertices, VkBuffer indices,
    std::uint32_t index_count) const
{
    begin_shadow_depth(command, depth_, extent, false);
    set_render_area(command, {{0, 0}, extent});
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    constexpr VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(command, 0, 1, &vertices, &offset);
    vkCmdBindIndexBuffer(command, indices, 0, VK_INDEX_TYPE_UINT32);
    vkCmdPushConstants(command, layout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(projection_), &projection_);
    vkCmdDrawIndexed(command, index_count, 1, 0, 0, 0);
    end_shadow_depth(command, depth_);
}
}
