// SPDX-License-Identifier: GPL-3.0-or-later
#include "rhi/vulkan/swapchain.hpp"

#include "rhi/vulkan/common.hpp"
#include "rhi/vulkan/resources.hpp"

#include <algorithm>
#include <array>
#include <limits>

namespace game_sa::vulkan
{
std::optional<VkSurfaceFormatKHR> choose_present_format(VkPhysicalDevice physical, VkSurfaceKHR surface)
{
    std::uint32_t count = 0;
    check(vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &count, nullptr), "vkGetPhysicalDeviceSurfaceFormatsKHR");
    if (count == 0)
        return std::nullopt;
    std::vector<VkSurfaceFormatKHR> formats(count);
    check(vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &count, formats.data()), "vkGetPhysicalDeviceSurfaceFormatsKHR");
    formats.resize(count);
    if (count == 1 && formats.front().format == VK_FORMAT_UNDEFINED &&
        formats.front().colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
        return VkSurfaceFormatKHR{VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};

    for (const auto preferred : {VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB,
            VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM})
    {
        const auto match = std::find_if(formats.begin(), formats.end(), [preferred](const auto& format) {
            return format.format == preferred && format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        });
        if (match != formats.end())
            return *match;
    }
    return std::nullopt;
}

Swapchain::~Swapchain()
{
    destroy_images();
    vkDestroyPipeline(device_, pipeline_, nullptr);
    vkDestroyShaderModule(device_, vertex_shader_, nullptr);
    vkDestroyShaderModule(device_, fragment_shader_, nullptr);
    vkDestroyPipelineLayout(device_, pipeline_layout_, nullptr);
    vkDestroyDescriptorPool(device_, pool_, nullptr);
    vkDestroyDescriptorSetLayout(device_, set_layout_, nullptr);
}

void Swapchain::destroy_images()
{
    for (const auto& image : images_)
    {
        vkDestroySemaphore(device_, image.render_finished, nullptr);
        vkDestroyImageView(device_, image.view, nullptr);
    }
    images_.clear();
    vkDestroySwapchainKHR(device_, handle_, nullptr);
    handle_ = VK_NULL_HANDLE;
}

bool Swapchain::recreate(VkPhysicalDevice physical, VkSurfaceKHR surface, RenderSize requested,
    std::uint32_t graphics_family, std::uint32_t present_family)
{
    VkSurfaceCapabilitiesKHR caps{};
    check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &caps),
        "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
    auto extent = caps.currentExtent;
    if (extent.width == std::numeric_limits<std::uint32_t>::max())
    {
        extent.width = std::clamp(requested.width, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(requested.height, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (extent.width == 0 || extent.height == 0)
        return false;
    const auto surface_format = choose_present_format(physical, surface);
    if (!surface_format || !(caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
        throw std::runtime_error("Vulkan surface needs a supported sRGB color space and color attachment usage");

    auto info = structure<VkSwapchainCreateInfoKHR>(VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR);
    info.surface = surface;
    info.minImageCount = std::max(caps.minImageCount, 2u);
    if (caps.maxImageCount)
        info.minImageCount = std::min(info.minImageCount, caps.maxImageCount);
    info.imageFormat = surface_format->format;
    info.imageColorSpace = surface_format->colorSpace;
    info.imageExtent = extent;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    const std::array families{graphics_family, present_family};
    if (graphics_family != present_family)
    {
        info.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        info.queueFamilyIndexCount = static_cast<std::uint32_t>(families.size());
        info.pQueueFamilyIndices = families.data();
    }
    info.preTransform = caps.currentTransform;
    for (auto alpha : {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
             VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR})
    {
        if (caps.supportedCompositeAlpha & alpha)
        {
            info.compositeAlpha = alpha;
            break;
        }
    }
    info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    info.clipped = VK_TRUE;
    info.oldSwapchain = handle_;
    VkSwapchainKHR replacement = VK_NULL_HANDLE;
    const auto result = vkCreateSwapchainKHR(device_, &info, nullptr, &replacement);
    // Passing oldSwapchain retires it even if creation fails.
    destroy_images();
    if (result == VK_ERROR_OUT_OF_DATE_KHR)
        return false;
    check(result, "vkCreateSwapchainKHR");
    handle_ = replacement;
    extent_ = extent;
    format_ = surface_format->format;

    std::uint32_t count = 0;
    check(vkGetSwapchainImagesKHR(device_, handle_, &count, nullptr), "vkGetSwapchainImagesKHR");
    std::vector<VkImage> handles(count);
    check(vkGetSwapchainImagesKHR(device_, handle_, &count, handles.data()), "vkGetSwapchainImagesKHR");
    images_.resize(count);
    const auto semaphore_info = structure<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        auto& image = images_[i];
        image.handle = handles[i];
        auto view = structure<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        view.image = image.handle;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = format_;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        check(vkCreateImageView(device_, &view, nullptr, &image.view), "vkCreateImageView (swapchain)");
        check(vkCreateSemaphore(device_, &semaphore_info, nullptr, &image.render_finished),
            "vkCreateSemaphore (present)");
    }
    return true;
}

void Swapchain::set_hdr_source(VkImageView view, const std::filesystem::path& shader_directory)
{
    if (!hdr_set_)
    {
        constexpr std::array bindings{
            VkDescriptorSetLayoutBinding{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            VkDescriptorSetLayoutBinding{1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        };
        auto layout = structure<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
        layout.bindingCount = exposure_ ? 2 : 1;
        layout.pBindings = bindings.data();
        check(vkCreateDescriptorSetLayout(device_, &layout, nullptr, &set_layout_), "vkCreateDescriptorSetLayout (present)");

        constexpr std::array sizes{
            VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1},
            VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1},
        };
        auto pool = structure<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
        pool.maxSets = 1;
        pool.poolSizeCount = layout.bindingCount;
        pool.pPoolSizes = sizes.data();
        check(vkCreateDescriptorPool(device_, &pool, nullptr, &pool_), "vkCreateDescriptorPool (present)");
        auto allocate = structure<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
        allocate.descriptorPool = pool_;
        allocate.descriptorSetCount = 1;
        allocate.pSetLayouts = &set_layout_;
        check(vkAllocateDescriptorSets(device_, &allocate, &hdr_set_), "vkAllocateDescriptorSets (present)");
        if (exposure_)
        {
            const VkDescriptorBufferInfo buffer{exposure_, 0, VK_WHOLE_SIZE};
            auto write = structure<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
            write.dstSet = hdr_set_;
            write.dstBinding = 1;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            write.pBufferInfo = &buffer;
            vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
        }

        const VkPushConstantRange gamma{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(std::uint32_t)};
        auto pipeline_layout = structure<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
        pipeline_layout.setLayoutCount = 1;
        pipeline_layout.pSetLayouts = &set_layout_;
        pipeline_layout.pushConstantRangeCount = 1;
        pipeline_layout.pPushConstantRanges = &gamma;
        check(vkCreatePipelineLayout(device_, &pipeline_layout, nullptr, &pipeline_layout_), "vkCreatePipelineLayout (present)");
        vertex_shader_ = load_shader(device_, shader_directory / "tonemap.vert.spv");
        fragment_shader_ = load_shader(device_, shader_directory /
            (exposure_ ? "tonemap-auto.frag.spv" : "tonemap.frag.spv"));
    }
    if (pipeline_format_ != format_)
        create_tonemap_pipeline();

    const VkDescriptorImageInfo image{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    auto write = structure<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
    write.dstSet = hdr_set_;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    write.pImageInfo = &image;
    vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
}

void Swapchain::create_tonemap_pipeline()
{
    vkDestroyPipeline(device_, pipeline_, nullptr);
    pipeline_ = VK_NULL_HANDLE;
    pipeline_ = create_fullscreen_pipeline(device_, vertex_shader_, fragment_shader_, exposure_ ? "PSAuto" : "PSMain",
        pipeline_layout_, format_);
    pipeline_format_ = format_;
}

VkResult Swapchain::acquire(VkSemaphore ready, std::uint32_t& index) const
{
    return vkAcquireNextImageKHR(device_, handle_, 25'000'000, ready, VK_NULL_HANDLE, &index);
}

void Swapchain::record(VkCommandBuffer command, std::uint32_t index) const
{
    const auto& image = images_[index];
    // The layout transition is ordered after the acquire semaphore's color-output wait.
    const auto to_color = image_transition(image.handle, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_NONE,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    auto dependency = structure<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &to_color;
    vkCmdPipelineBarrier2(command, &dependency);

    auto color = structure<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    color.imageView = image.view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    auto scope = structure<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
    scope.renderArea = {{0, 0}, extent_};
    scope.layerCount = 1;
    scope.colorAttachmentCount = 1;
    scope.pColorAttachments = &color;
    vkCmdBeginRendering(command, &scope);
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    set_render_area(command, scope.renderArea);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 0, 1, &hdr_set_, 0, nullptr);
    const std::uint32_t encode_srgb = format_ == VK_FORMAT_B8G8R8A8_UNORM || format_ == VK_FORMAT_R8G8B8A8_UNORM;
    vkCmdPushConstants(command, pipeline_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(encode_srgb), &encode_srgb);
    vkCmdDraw(command, 3, 1, 0, 0);
    vkCmdEndRendering(command);

    const auto to_present = image_transition(image.handle, VK_IMAGE_ASPECT_COLOR_BIT,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
        VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE);
    dependency.pImageMemoryBarriers = &to_present;
    vkCmdPipelineBarrier2(command, &dependency);
}

VkResult Swapchain::present(VkQueue queue, std::uint32_t index) const
{
    auto info = structure<VkPresentInfoKHR>(VK_STRUCTURE_TYPE_PRESENT_INFO_KHR);
    info.waitSemaphoreCount = 1;
    info.pWaitSemaphores = &images_[index].render_finished;
    info.swapchainCount = 1;
    info.pSwapchains = &handle_;
    info.pImageIndices = &index;
    return vkQueuePresentKHR(queue, &info);
}
}
