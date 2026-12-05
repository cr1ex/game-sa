// SPDX-License-Identifier: GPL-3.0-or-later
#include "rhi/vulkan/pilot_renderer.hpp"
#include "rhi/vulkan/common.hpp"
#if defined(GAME_SA_WITH_VULKAN_WINDOW)
#include "rhi/vulkan/swapchain.hpp"
#include "rhi/vulkan/window_renderer.hpp"
#endif

#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace game_sa
{
namespace
{
using vulkan::check;
using vulkan::image_transition;
using vulkan::structure;

constexpr auto color_format = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr auto depth_format = VK_FORMAT_D32_SFLOAT;
constexpr auto host_memory = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
constexpr auto shader_stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

struct Buffer
{
    VkBuffer handle = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
};

struct Target
{
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
};

class PilotRenderer
{
public:
    explicit PilotRenderer(RenderSize size) : size_(size) {}
    PilotRenderer(const PilotRenderer&) = delete;
    PilotRenderer& operator=(const PilotRenderer&) = delete;
    ~PilotRenderer();

    std::string run(const Scene& scene, const FrameConstants& frame,
        const std::filesystem::path& shader_directory, const std::filesystem::path& output);
#if defined(GAME_SA_WITH_VULKAN_WINDOW)
    void start_window(const Scene& scene, const std::filesystem::path& shader_directory,
        std::span<const char* const> extensions, const VulkanWindowRenderer::CreateSurface& create_surface);
    bool draw_window(const Camera& camera, RenderSize requested_size, double solar_hour);
    std::uint32_t swapchain_generation() const { return swapchain_generation_; }
#endif
    std::string device_name() const;

private:
    void create_instance(std::span<const char* const> extensions);
    void create_device();
    std::uint32_t memory_type(std::uint32_t supported, VkMemoryPropertyFlags flags) const;
    void create_buffer(Buffer& buffer, VkDeviceSize bytes, VkBufferUsageFlags usage);
    void upload(Buffer& buffer, const void* data, VkDeviceSize bytes);
    void create_target(Target& target, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect);
    void destroy_target(Target& target);
    void create_pipeline(const std::filesystem::path& shader_directory);
    void upload_scene(const Scene& scene);
    void create_frame_commands();
    void begin_frame_commands();
    void record_scene(const FrameConstants& frame) const;
    void capture(const FrameConstants& frame);
    void submit(const VkSemaphoreSubmitInfo* wait = nullptr, const VkSemaphoreSubmitInfo* signal = nullptr);
    void write_output(const std::filesystem::path& output) const;

    RenderSize size_;
    VkInstance instance_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    std::uint32_t family_ = 0;
    bool submitted_ = false;
    Buffer vertices_;
    Buffer indices_;
    Buffer readback_;
    Target color_;
    Target depth_;
    VkShaderModule vertex_shader_ = VK_NULL_HANDLE;
    VkShaderModule fragment_shader_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkCommandPool command_pool_ = VK_NULL_HANDLE;
    VkCommandBuffer command_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    std::uint32_t index_count_ = 0;
#if defined(GAME_SA_WITH_VULKAN_WINDOW)
    bool present_dirty_ = true;
    std::uint32_t present_family_ = 0;
    std::uint32_t swapchain_generation_ = 0;
    VkQueue present_queue_ = VK_NULL_HANDLE;
    VkSemaphore image_ready_ = VK_NULL_HANDLE;
    RenderSize requested_size_{};
    std::filesystem::path shader_directory_;
    std::unique_ptr<vulkan::Swapchain> swapchain_;
#endif
};

PilotRenderer::~PilotRenderer()
{
    if (device_)
    {
        if (submitted_ || surface_)
            vkDeviceWaitIdle(device_);

#if defined(GAME_SA_WITH_VULKAN_WINDOW)
        swapchain_.reset();
        vkDestroySemaphore(device_, image_ready_, nullptr);
#endif
        vkDestroyFence(device_, fence_, nullptr);
        vkDestroyCommandPool(device_, command_pool_, nullptr);
        vkDestroyPipeline(device_, pipeline_, nullptr);
        vkDestroyPipelineLayout(device_, layout_, nullptr);
        vkDestroyShaderModule(device_, vertex_shader_, nullptr);
        vkDestroyShaderModule(device_, fragment_shader_, nullptr);

        destroy_target(depth_);
        destroy_target(color_);
        for (const Buffer& buffer : {vertices_, indices_, readback_})
        {
            vkDestroyBuffer(device_, buffer.handle, nullptr);
            vkFreeMemory(device_, buffer.memory, nullptr);
        }
        vkDestroyDevice(device_, nullptr);
    }
    if (surface_)
        vkDestroySurfaceKHR(instance_, surface_, nullptr);
    if (instance_)
        vkDestroyInstance(instance_, nullptr);
}

bool supports_format(VkPhysicalDevice device, VkFormat format, VkFormatFeatureFlags needed)
{
    VkFormatProperties format_properties{};
    vkGetPhysicalDeviceFormatProperties(device, format, &format_properties);
    return (format_properties.optimalTilingFeatures & needed) == needed;
}

int device_rank(VkPhysicalDeviceType type)
{
    switch (type)
    {
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return 4;
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 3;
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return 2;
    case VK_PHYSICAL_DEVICE_TYPE_CPU: return 1;
    default: return 0;
    }
}

#if defined(GAME_SA_WITH_VULKAN_WINDOW)
bool supports_swapchain(VkPhysicalDevice device)
{
    std::uint32_t count = 0;
    check(vkEnumerateDeviceExtensionProperties(device, nullptr, &count, nullptr), "vkEnumerateDeviceExtensionProperties");
    if (count == 0)
        return false;
    std::vector<VkExtensionProperties> extensions(count);
    check(vkEnumerateDeviceExtensionProperties(device, nullptr, &count, extensions.data()),
        "vkEnumerateDeviceExtensionProperties");
    return std::any_of(extensions.begin(), extensions.begin() + count, [](const auto& extension) {
        return std::strcmp(extension.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0;
    });
}
#endif

void PilotRenderer::create_instance(std::span<const char* const> extensions)
{
    std::uint32_t version = 0;
    check(vkEnumerateInstanceVersion(&version), "vkEnumerateInstanceVersion");
    if (version < VK_API_VERSION_1_3)
        throw std::runtime_error("Vulkan loader must support API 1.3");

    auto app = structure<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
    app.pApplicationName = "game-sa world pilot";
    app.apiVersion = VK_API_VERSION_1_3;
    auto instance_info = structure<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
    instance_info.pApplicationInfo = &app;
    instance_info.enabledExtensionCount = static_cast<std::uint32_t>(extensions.size());
    instance_info.ppEnabledExtensionNames = extensions.data();
    check(vkCreateInstance(&instance_info, nullptr, &instance_), "vkCreateInstance");
}

void PilotRenderer::create_device()
{
    std::uint32_t count = 0;
    check(vkEnumeratePhysicalDevices(instance_, &count, nullptr), "vkEnumeratePhysicalDevices");
    std::vector<VkPhysicalDevice> devices(count);
    if (count != 0)
        check(vkEnumeratePhysicalDevices(instance_, &count, devices.data()), "vkEnumeratePhysicalDevices");
    devices.resize(count);

    int best_rank = -1;
    constexpr auto no_queue = std::numeric_limits<std::uint32_t>::max();
    const VkFormatFeatureFlags color_features = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
        (surface_ ? VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT : VK_FORMAT_FEATURE_TRANSFER_SRC_BIT);
    for (VkPhysicalDevice candidate : devices)
    {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(candidate, &properties);
        if (properties.apiVersion < VK_API_VERSION_1_3 ||
            properties.limits.maxFramebufferWidth < size_.width ||
            properties.limits.maxFramebufferHeight < size_.height ||
            properties.limits.maxImageDimension2D < std::max(size_.width, size_.height) ||
            device_rank(properties.deviceType) <= best_rank)
            continue;

        auto modern_features = structure<VkPhysicalDeviceVulkan13Features>(
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
        auto features = structure<VkPhysicalDeviceFeatures2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
        features.pNext = &modern_features;
        vkGetPhysicalDeviceFeatures2(candidate, &features);
        if (!modern_features.dynamicRendering || !modern_features.synchronization2 ||
            !supports_format(candidate, color_format, color_features) ||
            !supports_format(candidate, depth_format, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT))
            continue;
#if defined(GAME_SA_WITH_VULKAN_WINDOW)
        if (surface_ && !supports_swapchain(candidate))
            continue;
#endif

        std::uint32_t families_count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &families_count, nullptr);
        std::vector<VkQueueFamilyProperties> families(families_count);
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &families_count, families.data());
        std::uint32_t graphics_family = no_queue;
#if defined(GAME_SA_WITH_VULKAN_WINDOW)
        std::uint32_t presentation_family = no_queue;
#endif
        for (std::uint32_t i = 0; i < families_count; ++i)
        {
            if (families[i].queueCount == 0)
                continue;
            const bool graphics = (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;
            if (graphics && graphics_family == no_queue)
                graphics_family = i;
            if (!surface_ && graphics)
                break;
#if defined(GAME_SA_WITH_VULKAN_WINDOW)
            if (surface_)
            {
                VkBool32 present = VK_FALSE;
                check(vkGetPhysicalDeviceSurfaceSupportKHR(candidate, i, surface_, &present),
                    "vkGetPhysicalDeviceSurfaceSupportKHR");
                if (present && presentation_family == no_queue)
                    presentation_family = i;
                if (graphics && present)
                {
                    graphics_family = i;
                    presentation_family = i;
                    break;
                }
            }
#endif
        }
        if (graphics_family == no_queue)
            continue;
#if defined(GAME_SA_WITH_VULKAN_WINDOW)
        if (surface_ && (presentation_family == no_queue || !vulkan::choose_present_format(candidate, surface_)))
            continue;
        present_family_ = presentation_family;
#endif
        physical_ = candidate;
        family_ = graphics_family;
        best_rank = device_rank(properties.deviceType);
    }

    if (!physical_)
        throw std::runtime_error(surface_ ?
            "No Vulkan 1.3 device with graphics, presentation and the pilot color/depth formats" :
            "No Vulkan 1.3 device with a graphics queue and the pilot color/depth formats");

    const float priority = 1;
    std::array<VkDeviceQueueCreateInfo, 2> queues{};
    queues[0] = structure<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
    queues[0].queueFamilyIndex = family_;
    queues[0].queueCount = 1;
    queues[0].pQueuePriorities = &priority;
    auto features = structure<VkPhysicalDeviceVulkan13Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
    features.dynamicRendering = VK_TRUE;
    features.synchronization2 = VK_TRUE;
    auto info = structure<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
    info.pNext = &features;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = queues.data();
#if defined(GAME_SA_WITH_VULKAN_WINDOW)
    constexpr const char* swapchain_extension = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    if (surface_)
    {
        info.enabledExtensionCount = 1;
        info.ppEnabledExtensionNames = &swapchain_extension;
        if (family_ != present_family_)
        {
            queues[1] = queues[0];
            queues[1].queueFamilyIndex = present_family_;
            info.queueCreateInfoCount = 2;
        }
    }
#endif
    check(vkCreateDevice(physical_, &info, nullptr, &device_), "vkCreateDevice");
    vkGetDeviceQueue(device_, family_, 0, &queue_);
#if defined(GAME_SA_WITH_VULKAN_WINDOW)
    if (surface_)
        vkGetDeviceQueue(device_, present_family_, 0, &present_queue_);
#endif
}

std::uint32_t PilotRenderer::memory_type(std::uint32_t supported, VkMemoryPropertyFlags flags) const
{
    VkPhysicalDeviceMemoryProperties properties{};
    vkGetPhysicalDeviceMemoryProperties(physical_, &properties);
    for (std::uint32_t i = 0; i < properties.memoryTypeCount; ++i)
    {
        if ((supported & (1u << i)) && (properties.memoryTypes[i].propertyFlags & flags) == flags)
            return i;
    }
    throw std::runtime_error("No suitable Vulkan memory type for the pilot");
}

void PilotRenderer::create_buffer(Buffer& buffer, VkDeviceSize bytes, VkBufferUsageFlags usage)
{
    auto info = structure<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    info.size = bytes;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    check(vkCreateBuffer(device_, &info, nullptr, &buffer.handle), "vkCreateBuffer");

    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device_, buffer.handle, &requirements);
    auto allocation = structure<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = memory_type(requirements.memoryTypeBits, host_memory);
    check(vkAllocateMemory(device_, &allocation, nullptr, &buffer.memory), "vkAllocateMemory (buffer)");
    check(vkBindBufferMemory(device_, buffer.handle, buffer.memory, 0), "vkBindBufferMemory");
}

void PilotRenderer::upload(Buffer& buffer, const void* data, VkDeviceSize bytes)
{
    void* mapped = nullptr;
    check(vkMapMemory(device_, buffer.memory, 0, bytes, 0, &mapped), "vkMapMemory (upload)");
    std::memcpy(mapped, data, static_cast<std::size_t>(bytes));
    vkUnmapMemory(device_, buffer.memory);
}

void PilotRenderer::create_target(Target& target, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect)
{
    auto info = structure<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {size_.width, size_.height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    check(vkCreateImage(device_, &info, nullptr, &target.image), "vkCreateImage");

    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device_, target.image, &requirements);
    auto allocation = structure<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    check(vkAllocateMemory(device_, &allocation, nullptr, &target.memory), "vkAllocateMemory (image)");
    check(vkBindImageMemory(device_, target.image, target.memory, 0), "vkBindImageMemory");

    auto view = structure<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    view.image = target.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.subresourceRange = {aspect, 0, 1, 0, 1};
    check(vkCreateImageView(device_, &view, nullptr, &target.view), "vkCreateImageView");
}

void PilotRenderer::create_pipeline(const std::filesystem::path& shader_directory)
{
    vertex_shader_ = vulkan::load_shader(device_, shader_directory / "pilot.vert.spv");
    fragment_shader_ = vulkan::load_shader(device_, shader_directory / "pilot.frag.spv");

    const VkPushConstantRange constants{shader_stages, 0, sizeof(FrameConstants)};
    auto layout = structure<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &constants;
    check(vkCreatePipelineLayout(device_, &layout, nullptr, &layout_), "vkCreatePipelineLayout");

    auto vertex_stage = structure<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    vertex_stage.stage = VK_SHADER_STAGE_VERTEX_BIT;
    vertex_stage.module = vertex_shader_;
    vertex_stage.pName = "VSMain";
    auto fragment_stage = vertex_stage;
    fragment_stage.stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    fragment_stage.module = fragment_shader_;
    fragment_stage.pName = "PSMain";
    const std::array stages{vertex_stage, fragment_stage};

    const VkVertexInputBindingDescription binding{0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
    const std::array<VkVertexInputAttributeDescription, 6> attributes{{
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, position)},
        {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, normal)},
        {2, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, base_color)},
        {3, 0, VK_FORMAT_R32_SFLOAT, offsetof(Vertex, roughness)},
        {4, 0, VK_FORMAT_R32_SFLOAT, offsetof(Vertex, metallic)},
        {5, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, emissive)},
    }};
    auto input = structure<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
    input.vertexBindingDescriptionCount = 1;
    input.pVertexBindingDescriptions = &binding;
    input.vertexAttributeDescriptionCount = static_cast<std::uint32_t>(attributes.size());
    input.pVertexAttributeDescriptions = attributes.data();

    auto assembly = structure<VkPipelineInputAssemblyStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    auto view = structure<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
    view.viewportCount = 1;
    view.scissorCount = 1;
    constexpr std::array dynamic_states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    auto dynamic = structure<VkPipelineDynamicStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
    dynamic.dynamicStateCount = static_cast<std::uint32_t>(dynamic_states.size());
    dynamic.pDynamicStates = dynamic_states.data();

    auto raster = structure<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;

    auto samples = structure<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    auto depth = structure<VkPipelineDepthStencilStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
    depth.depthTestEnable = VK_TRUE;
    depth.depthWriteEnable = VK_TRUE;
    depth.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;

    VkPipelineColorBlendAttachmentState output{};
    output.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    auto blend = structure<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
    blend.attachmentCount = 1;
    blend.pAttachments = &output;
    auto rendering = structure<VkPipelineRenderingCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &color_format;
    rendering.depthAttachmentFormat = depth_format;

    auto info = structure<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    info.pNext = &rendering;
    info.stageCount = static_cast<std::uint32_t>(stages.size());
    info.pStages = stages.data();
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &view;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &samples;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = layout_;
    check(vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline_), "vkCreateGraphicsPipelines");
}

void PilotRenderer::create_frame_commands()
{
    auto pool = structure<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    pool.queueFamilyIndex = family_;
    pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    check(vkCreateCommandPool(device_, &pool, nullptr, &command_pool_), "vkCreateCommandPool");
    auto allocation = structure<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    allocation.commandPool = command_pool_;
    allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocation.commandBufferCount = 1;
    check(vkAllocateCommandBuffers(device_, &allocation, &command_), "vkAllocateCommandBuffers");
    auto fence_info = structure<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
    fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    check(vkCreateFence(device_, &fence_info, nullptr, &fence_), "vkCreateFence");
}

void PilotRenderer::begin_frame_commands()
{
    check(vkResetCommandPool(device_, command_pool_, 0), "vkResetCommandPool");
    auto begin = structure<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(command_, &begin), "vkBeginCommandBuffer");
}

void PilotRenderer::record_scene(const FrameConstants& frame) const
{
    const std::array barriers{
        image_transition(color_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE,
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT),
        image_transition(depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE,
            VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
            VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT),
    };
    auto dependency = structure<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    dependency.imageMemoryBarrierCount = static_cast<std::uint32_t>(barriers.size());
    dependency.pImageMemoryBarriers = barriers.data();
    vkCmdPipelineBarrier2(command_, &dependency);

    const float daylight = frame.sun_color_and_daylight[3];
    auto color = structure<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    color.imageView = color_.view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.clearValue.color = {{0.013f + 0.31f * daylight, 0.019f + 0.49f * daylight, 0.031f + 0.72f * daylight, 1}};
    auto depth = structure<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    depth.imageView = depth_.view;
    depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depth.clearValue.depthStencil = {0, 0};

    auto scope = structure<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
    scope.renderArea = {{0, 0}, {size_.width, size_.height}};
    scope.layerCount = 1;
    scope.colorAttachmentCount = 1;
    scope.pColorAttachments = &color;
    scope.pDepthAttachment = &depth;
    vkCmdBeginRendering(command_, &scope);
    vkCmdBindPipeline(command_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    vulkan::set_render_area(command_, scope.renderArea);
    constexpr VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(command_, 0, 1, &vertices_.handle, &offset);
    vkCmdBindIndexBuffer(command_, indices_.handle, 0, VK_INDEX_TYPE_UINT32);
    vkCmdPushConstants(command_, layout_, shader_stages, 0, sizeof(frame), &frame);
    vkCmdDrawIndexed(command_, index_count_, 1, 0, 0, 0);
    vkCmdEndRendering(command_);
}

void PilotRenderer::capture(const FrameConstants& frame)
{
    begin_frame_commands();
    record_scene(frame);
    const auto to_copy = image_transition(color_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    auto dependency = structure<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &to_copy;
    vkCmdPipelineBarrier2(command_, &dependency);

    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {size_.width, size_.height, 1};
    vkCmdCopyImageToBuffer(command_, color_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback_.handle, 1, &copy);

    auto to_host = structure<VkBufferMemoryBarrier2>(VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2);
    to_host.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    to_host.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    to_host.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    to_host.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    to_host.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_host.buffer = readback_.handle;
    to_host.size = VK_WHOLE_SIZE;
    auto host = structure<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    host.bufferMemoryBarrierCount = 1;
    host.pBufferMemoryBarriers = &to_host;
    vkCmdPipelineBarrier2(command_, &host);
    submit();
    check(vkWaitForFences(device_, 1, &fence_, VK_TRUE, 30'000'000'000), "vkWaitForFences");
    submitted_ = false;
}

void PilotRenderer::submit(const VkSemaphoreSubmitInfo* wait, const VkSemaphoreSubmitInfo* signal)
{
    check(vkEndCommandBuffer(command_), "vkEndCommandBuffer");
    check(vkResetFences(device_, 1, &fence_), "vkResetFences");
    auto command_info = structure<VkCommandBufferSubmitInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO);
    command_info.commandBuffer = command_;
    command_info.deviceMask = 1;
    auto submit = structure<VkSubmitInfo2>(VK_STRUCTURE_TYPE_SUBMIT_INFO_2);
    submit.commandBufferInfoCount = 1;
    submit.pCommandBufferInfos = &command_info;
    if (wait)
    {
        submit.waitSemaphoreInfoCount = 1;
        submit.pWaitSemaphoreInfos = wait;
    }
    if (signal)
    {
        submit.signalSemaphoreInfoCount = 1;
        submit.pSignalSemaphoreInfos = signal;
    }
    check(vkQueueSubmit2(queue_, 1, &submit, fence_), "vkQueueSubmit2");
    submitted_ = true;
}

float half_to_float(std::uint16_t bits)
{
    const int exponent = (bits >> 10) & 31;
    const int mantissa = bits & 1023;
    if (exponent == 31)
        throw std::runtime_error("Pilot frame contains a non-finite color");
    const float value = exponent == 0 ? std::ldexp(static_cast<float>(mantissa), -24)
        : std::ldexp(static_cast<float>(mantissa + 1024), exponent - 25);
    return bits & 0x8000 ? -value : value;
}

unsigned char to_ppm_channel(std::uint16_t half)
{
    const float hdr = std::max(half_to_float(half), 0.0f);
    const float mapped = hdr / (1 + hdr);
    const float srgb = mapped <= 0.0031308f ? 12.92f * mapped : 1.055f * std::pow(mapped, 1.f / 2.4f) - 0.055f;
    return static_cast<unsigned char>(std::lround(255 * std::clamp(srgb, 0.f, 1.f)));
}

void PilotRenderer::write_output(const std::filesystem::path& output) const
{
    const std::size_t pixels = static_cast<std::size_t>(size_.width) * size_.height;
    std::vector<std::uint16_t> hdr(pixels * 4);
    const VkDeviceSize bytes = hdr.size() * sizeof(hdr.front());
    void* mapped = nullptr;
    check(vkMapMemory(device_, readback_.memory, 0, bytes, 0, &mapped), "vkMapMemory (readback)");
    std::memcpy(hdr.data(), mapped, static_cast<std::size_t>(bytes));
    vkUnmapMemory(device_, readback_.memory);

    std::vector<unsigned char> rgb(pixels * 3);
    for (std::size_t i = 0; i < pixels; ++i)
    {
        for (std::size_t channel = 0; channel < 3; ++channel)
            rgb[3 * i + channel] = to_ppm_channel(hdr[4 * i + channel]);
    }

    std::ofstream file(output, std::ios::binary);
    file << "P6\n" << size_.width << ' ' << size_.height << "\n255\n";
    file.write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    file.close();
    if (!file)
        throw std::runtime_error("Could not write preview: " + output.string());
}

std::string PilotRenderer::run(const Scene& scene, const FrameConstants& frame,
    const std::filesystem::path& shader_directory, const std::filesystem::path& output)
{
    create_instance({});
    create_device();
    create_target(color_, color_format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        VK_IMAGE_ASPECT_COLOR_BIT);
    create_target(depth_, depth_format, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);

    const auto readback_bytes = static_cast<VkDeviceSize>(size_.width) * size_.height * 4 * sizeof(std::uint16_t);
    create_buffer(readback_, readback_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    upload_scene(scene);
    create_pipeline(shader_directory);
    create_frame_commands();
    capture(frame);
    write_output(output);
    return device_name();
}

void PilotRenderer::upload_scene(const Scene& scene)
{
    const auto vertex_bytes = scene.vertices.size() * sizeof(Vertex);
    const auto index_bytes = scene.indices.size() * sizeof(std::uint32_t);
    create_buffer(vertices_, vertex_bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    create_buffer(indices_, index_bytes, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    upload(vertices_, scene.vertices.data(), vertex_bytes);
    upload(indices_, scene.indices.data(), index_bytes);
    index_count_ = static_cast<std::uint32_t>(scene.indices.size());
}

void PilotRenderer::destroy_target(Target& target)
{
    vkDestroyImageView(device_, target.view, nullptr);
    vkDestroyImage(device_, target.image, nullptr);
    vkFreeMemory(device_, target.memory, nullptr);
    target = {};
}

std::string PilotRenderer::device_name() const
{
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical_, &properties);
    return properties.deviceName;
}

#if defined(GAME_SA_WITH_VULKAN_WINDOW)
void PilotRenderer::start_window(const Scene& scene, const std::filesystem::path& shader_directory,
    std::span<const char* const> extensions, const VulkanWindowRenderer::CreateSurface& create_surface)
{
    create_instance(extensions);
    surface_ = create_surface(instance_);
    if (!surface_)
        throw std::runtime_error("Vulkan platform did not create a surface");
    create_device();
    upload_scene(scene);
    create_pipeline(shader_directory);
    create_frame_commands();
    const auto semaphore = structure<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
    check(vkCreateSemaphore(device_, &semaphore, nullptr, &image_ready_), "vkCreateSemaphore (acquire)");
    shader_directory_ = shader_directory;
    swapchain_ = std::make_unique<vulkan::Swapchain>(device_);
}

bool PilotRenderer::draw_window(const Camera& camera, RenderSize requested_size, double solar_hour)
{
    if (requested_size.width == 0 || requested_size.height == 0)
        return false;
    if (present_dirty_ || requested_size.width != requested_size_.width || requested_size.height != requested_size_.height)
    {
        // Wait for both queues before retiring the old swapchain and its per-image semaphores.
        check(vkDeviceWaitIdle(device_), "vkDeviceWaitIdle (resize)");
        present_dirty_ = true;
        if (!swapchain_->recreate(physical_, surface_, requested_size, family_, present_family_))
            return false;
        const auto extent = swapchain_->extent();
        requested_size_ = requested_size;
        size_ = {extent.width, extent.height};
        destroy_target(depth_);
        destroy_target(color_);
        create_target(color_, color_format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT);
        create_target(depth_, depth_format, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
        swapchain_->set_hdr_source(color_.view, shader_directory_);
        present_dirty_ = false;
        ++swapchain_generation_;
    }

    check(vkWaitForFences(device_, 1, &fence_, VK_TRUE, 30'000'000'000), "vkWaitForFences");
    submitted_ = false;
    std::uint32_t image = 0;
    const auto acquired = swapchain_->acquire(image_ready_, image);
    if (acquired == VK_ERROR_OUT_OF_DATE_KHR)
    {
        present_dirty_ = true;
        return false;
    }
    if (acquired == VK_TIMEOUT || acquired == VK_NOT_READY)
        return false;
    if (acquired != VK_SUBOPTIMAL_KHR)
        check(acquired, "vkAcquireNextImageKHR");

    begin_frame_commands();
    record_scene(make_camera_frame(camera, size_, solar_hour));
    swapchain_->record(command_, color_.image, image);

    auto ready = structure<VkSemaphoreSubmitInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO);
    ready.semaphore = image_ready_;
    ready.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    auto done = structure<VkSemaphoreSubmitInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO);
    // Reacquiring this image orders the signal after the previous present wait on its semaphore.
    done.semaphore = swapchain_->render_finished(image);
    done.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    submit(&ready, &done);

    const auto presented = swapchain_->present(present_queue_, image);
    if (presented != VK_ERROR_OUT_OF_DATE_KHR && presented != VK_SUBOPTIMAL_KHR)
        check(presented, "vkQueuePresentKHR");
    present_dirty_ = acquired == VK_SUBOPTIMAL_KHR || presented != VK_SUCCESS;
    return presented != VK_ERROR_OUT_OF_DATE_KHR;
}
#endif
}

std::string render_vulkan_preview(const Scene& scene, const FrameConstants& frame, RenderSize size,
    const std::filesystem::path& shader_directory, const std::filesystem::path& output)
{
    return PilotRenderer(size).run(scene, frame, shader_directory, output);
}

#if defined(GAME_SA_WITH_VULKAN_WINDOW)
struct VulkanWindowRenderer::Impl
{
    PilotRenderer renderer{{0, 0}};
};

VulkanWindowRenderer::VulkanWindowRenderer(const Scene& scene, const std::filesystem::path& shader_directory,
    std::span<const char* const> instance_extensions, const CreateSurface& create_surface)
    : impl_(std::make_unique<Impl>())
{
    impl_->renderer.start_window(scene, shader_directory, instance_extensions, create_surface);
}

VulkanWindowRenderer::~VulkanWindowRenderer() = default;

bool VulkanWindowRenderer::draw(const Camera& camera, RenderSize requested_size, double solar_hour)
{
    return impl_->renderer.draw_window(camera, requested_size, solar_hour);
}

std::string VulkanWindowRenderer::device_name() const
{
    return impl_->renderer.device_name();
}

std::uint32_t VulkanWindowRenderer::swapchain_generation() const
{
    return impl_->renderer.swapchain_generation();
}
#endif
}
