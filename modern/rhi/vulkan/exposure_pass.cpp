// SPDX-License-Identifier: GPL-3.0-or-later
#include "rhi/vulkan/exposure_pass.hpp"
#include "rhi/vulkan/common.hpp"

#include <array>
#include <cstddef>
#include <cstring>

namespace game_sa::vulkan
{
namespace
{
struct MeterSettings
{
    MeteringRegion region;
    float inverse_pre_exposure;
    float elapsed_seconds;
};

struct MeterResult
{
    std::array<std::uint32_t, GAME_SA_HDR_BINS> histogram;
    float luminance;
    float ev100;
    float applied_ev100;
};

static_assert(sizeof(MeterSettings) == 24);
static_assert(sizeof(MeterResult) == 268);
static_assert(offsetof(MeterResult, applied_ev100) == 264);
constexpr std::uint32_t group_size = GAME_SA_HDR_METER_GROUP_SIZE;
static_assert(group_size * group_size == GAME_SA_HDR_BINS);

VkPipeline create_compute_pipeline(VkDevice device, VkPipelineLayout layout, const std::filesystem::path& path,
    const char* entry)
{
    const auto module = load_shader(device, path);
    auto info = structure<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
    info.stage = structure<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.module = module;
    info.stage.pName = entry;
    info.layout = layout;
    VkPipeline pipeline = VK_NULL_HANDLE;
    const auto result = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline);
    vkDestroyShaderModule(device, module, nullptr);
    check(result, "vkCreateComputePipelines (exposure)");
    return pipeline;
}

void buffer_barrier(VkCommandBuffer command, VkBuffer buffer, VkPipelineStageFlags2 source_stage,
    VkAccessFlags2 source_access, VkPipelineStageFlags2 target_stage, VkAccessFlags2 target_access)
{
    auto barrier = structure<VkBufferMemoryBarrier2>(VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2);
    barrier.srcStageMask = source_stage;
    barrier.srcAccessMask = source_access;
    barrier.dstStageMask = target_stage;
    barrier.dstAccessMask = target_access;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = buffer;
    barrier.size = VK_WHOLE_SIZE;
    auto dependency = structure<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    dependency.bufferMemoryBarrierCount = 1;
    dependency.pBufferMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(command, &dependency);
}
}

ExposurePass::~ExposurePass()
{
    vkDestroyPipeline(device_, reduce_, nullptr);
    vkDestroyPipeline(device_, histogram_, nullptr);
    vkDestroyPipelineLayout(device_, layout_, nullptr);
    vkDestroyDescriptorPool(device_, pool_, nullptr);
    vkDestroyDescriptorSetLayout(device_, set_layout_, nullptr);
    destroy_buffer(device_, result_);
}

void ExposurePass::create(VkPhysicalDevice physical, const std::filesystem::path& shader_directory)
{
    create_host_buffer(physical, device_, result_, sizeof(MeterResult),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    MeterResult initial{};
    initial.applied_ev100 = pilot_exposure_ev100;
    upload_bytes(device_, result_, &initial, sizeof(initial));

    constexpr std::array bindings{
        VkDescriptorSetLayoutBinding{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        VkDescriptorSetLayoutBinding{1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    };
    auto set_info = structure<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    set_info.bindingCount = static_cast<std::uint32_t>(bindings.size());
    set_info.pBindings = bindings.data();
    check(vkCreateDescriptorSetLayout(device_, &set_info, nullptr, &set_layout_), "vkCreateDescriptorSetLayout (exposure)");

    constexpr std::array sizes{
        VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1},
        VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1},
    };
    auto pool_info = structure<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    pool_info.maxSets = 1;
    pool_info.poolSizeCount = static_cast<std::uint32_t>(sizes.size());
    pool_info.pPoolSizes = sizes.data();
    check(vkCreateDescriptorPool(device_, &pool_info, nullptr, &pool_), "vkCreateDescriptorPool (exposure)");

    auto allocation = structure<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    allocation.descriptorPool = pool_;
    allocation.descriptorSetCount = 1;
    allocation.pSetLayouts = &set_layout_;
    check(vkAllocateDescriptorSets(device_, &allocation, &set_), "vkAllocateDescriptorSets (exposure)");

    const VkDescriptorBufferInfo buffer{result_.handle, 0, sizeof(MeterResult)};
    auto write = structure<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
    write.dstSet = set_;
    write.dstBinding = 1;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.pBufferInfo = &buffer;
    vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);

    constexpr VkPushConstantRange constants{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(MeterSettings)};
    auto layout_info = structure<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &set_layout_;
    layout_info.pushConstantRangeCount = 1;
    layout_info.pPushConstantRanges = &constants;
    check(vkCreatePipelineLayout(device_, &layout_info, nullptr, &layout_), "vkCreatePipelineLayout (exposure)");
    histogram_ = create_compute_pipeline(device_, layout_, shader_directory / "exposure-histogram.comp.spv", "CSHistogram");
    reduce_ = create_compute_pipeline(device_, layout_, shader_directory / "exposure-reduce.comp.spv", "CSReduce");
}

void ExposurePass::set_hdr_source(VkImageView view)
{
    const VkDescriptorImageInfo image{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    auto write = structure<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
    write.dstSet = set_;
    write.dstBinding = 0;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    write.pImageInfo = &image;
    vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
}

void ExposurePass::record(VkCommandBuffer command, RenderSize size, float elapsed_seconds, bool readback) const
{
    constexpr auto compute = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    constexpr auto read_write = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    vkCmdFillBuffer(command, result_.handle, 0, sizeof(MeterResult::histogram), 0);
    buffer_barrier(command, result_.handle, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
        compute, read_write);

    const MeterSettings settings{metering_region(size), static_cast<float>(1.0 / pilot_pre_exposure), elapsed_seconds};
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, histogram_);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set_, 0, nullptr);
    vkCmdPushConstants(command, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(settings), &settings);
    vkCmdDispatch(command, (settings.region.width + group_size - 1) / group_size,
        (settings.region.height + group_size - 1) / group_size, 1);
    buffer_barrier(command, result_.handle, compute, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, compute, read_write);

    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, reduce_);
    vkCmdDispatch(command, 1, 1, 1);
    // The next frame reads the previous EV in compute. This frame also reads it during tone mapping.
    const auto stages = compute | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
        (readback ? VK_PIPELINE_STAGE_2_HOST_BIT : VK_PIPELINE_STAGE_2_NONE);
    const auto accesses = VK_ACCESS_2_SHADER_STORAGE_READ_BIT |
        (readback ? VK_ACCESS_2_HOST_READ_BIT : VK_ACCESS_2_NONE);
    buffer_barrier(command, result_.handle, compute | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
        VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT, stages, accesses);
}

ExposureMeasurement ExposurePass::read() const
{
    MeterResult result{};
    void* mapped = nullptr;
    check(vkMapMemory(device_, result_.memory, 0, sizeof(result), 0, &mapped), "vkMapMemory (exposure)");
    std::memcpy(&result, mapped, sizeof(result));
    vkUnmapMemory(device_, result_.memory);
    return {result.histogram, result.luminance, result.ev100, result.applied_ev100};
}
}
