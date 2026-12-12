// SPDX-License-Identifier: GPL-3.0-or-later
#include "rhi/vulkan/pilot_renderer.hpp"
#include "core/write_binary_atomic.hpp"
#include "render/ggx_constants.h"
#include "rhi/vulkan/atmosphere_pass.hpp"
#include "rhi/vulkan/common.hpp"
#include "rhi/vulkan/sky_prefilter.hpp"
#include "rhi/vulkan/spot_shadow_pass.hpp"
#include "rhi/vulkan/sun_shadow_pass.hpp"
#if defined(GAME_SA_WITH_VULKAN_WINDOW)
#include "rhi/vulkan/exposure_pass.hpp"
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
#include <memory>
#include <ostream>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace game_sa
{
namespace
{
using vulkan::check;
using vulkan::Buffer;
using vulkan::Image;
using vulkan::image_transition;
using vulkan::structure;

constexpr auto color_format = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr auto depth_format = VK_FORMAT_D32_SFLOAT;
constexpr auto brdf_format = VK_FORMAT_R16G16_SFLOAT;
constexpr VkExtent2D brdf_extent{GAME_SA_BRDF_LUT_SIZE, GAME_SA_BRDF_LUT_SIZE};
constexpr auto shader_stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

struct alignas(16) LocalLightUniform
{
    std::array<float, 4> position_and_intensity; // xyz meters, w pre-exposed candela
    std::array<float, 4> color_and_outer_cosine;
    std::array<float, 4> direction_and_inner_cosine;
    SpotShadowProjection shadow_projection;
};

static_assert(sizeof(LocalLightUniform) == 112);

class PilotRenderer
{
public:
    explicit PilotRenderer(RenderSize size) : size_(size) {}
    PilotRenderer(const PilotRenderer&) = delete;
    PilotRenderer& operator=(const PilotRenderer&) = delete;
    ~PilotRenderer();

    VulkanPreview run(const Scene& scene, const FrameConstants& frame, const std::filesystem::path& shader_directory,
        const std::filesystem::path& output, bool measure_exposure, bool sun_shadows, bool spot_shadows,
        const ReferenceIbl& reference_ibl);
    void bake_sky_cube(const FrameConstants& frame, const std::filesystem::path& shader_directory,
        const std::filesystem::path& output);
    void prefilter_sky_cube(const std::filesystem::path& input, const std::filesystem::path& shader_directory,
        const std::filesystem::path& output);
#if defined(GAME_SA_WITH_VULKAN_WINDOW)
    void start_window(const Scene& scene, const std::filesystem::path& shader_directory,
        std::span<const char* const> extensions, const VulkanWindowRenderer::CreateSurface& create_surface,
        bool measure_exposure, bool auto_exposure, bool sun_shadows, bool spot_shadows);
    VulkanWindowFrame draw_window(const Camera& camera, RenderSize requested_size, double solar_hour,
        std::chrono::nanoseconds visible_time);
    std::uint32_t swapchain_generation() const { return swapchain_generation_; }
#endif
    std::string device_name() const;

private:
    void create_instance(std::span<const char* const> extensions);
    void create_device(bool require_compute = false, bool require_sampleable_depth = false,
        bool require_brdf_lut = false);
    void create_frame_targets(VkImageUsageFlags color_usage);
    void create_local_light(const PointLight& light);
    void create_pipeline(const std::filesystem::path& shader_directory);
    void upload_scene(const Scene& scene);
    void load_brdf_lut(const std::filesystem::path& path);
    void initialize_scene(const Scene& scene, const std::filesystem::path& shader_directory, bool sun_shadows,
        bool spot_shadows);
    void create_frame_commands();
    void begin_frame_commands();
    void record_scene(const FrameConstants& frame);
    void capture(const FrameConstants& frame);
    std::vector<std::uint16_t> read_hdr(std::size_t pixels) const;
    void submit(const VkSemaphoreSubmitInfo* wait = nullptr, const VkSemaphoreSubmitInfo* signal = nullptr);
    std::optional<ExposureMeasurement> write_output(const std::filesystem::path& output, bool measure_exposure) const;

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
    Image color_;
    Image depth_;
    Image brdf_lut_;
    Buffer brdf_staging_;
    std::unique_ptr<vulkan::AtmospherePass> atmosphere_;
    std::unique_ptr<vulkan::SkyPrefilterPass> sky_prefilter_;
    std::unique_ptr<vulkan::SunShadowPass> sun_shadow_;
    std::unique_ptr<vulkan::SpotShadowPass> spot_shadow_;
    Buffer local_light_;
    VkDescriptorSetLayout local_light_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool local_light_pool_ = VK_NULL_HANDLE;
    VkDescriptorSet local_light_set_ = VK_NULL_HANDLE;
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
    std::unique_ptr<vulkan::ExposurePass> exposure_meter_;
    std::chrono::nanoseconds exposure_time_{};
    std::uint32_t reported_generation_ = 0;
    bool auto_exposure_ = false;
    bool measure_exposure_ = false;
    bool exposure_pending_ = false;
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
        exposure_meter_.reset();
        vkDestroySemaphore(device_, image_ready_, nullptr);
#endif
        vkDestroyFence(device_, fence_, nullptr);
        vkDestroyCommandPool(device_, command_pool_, nullptr);
        vkDestroyPipeline(device_, pipeline_, nullptr);
        vkDestroyPipelineLayout(device_, layout_, nullptr);
        vkDestroyShaderModule(device_, vertex_shader_, nullptr);
        vkDestroyShaderModule(device_, fragment_shader_, nullptr);

        atmosphere_.reset();
        sky_prefilter_.reset();
        vulkan::destroy_image(device_, brdf_lut_);
        vulkan::destroy_buffer(device_, brdf_staging_);
        sun_shadow_.reset();
        vkDestroyDescriptorPool(device_, local_light_pool_, nullptr);
        vkDestroyDescriptorSetLayout(device_, local_light_layout_, nullptr);
        vulkan::destroy_buffer(device_, local_light_);
        spot_shadow_.reset();
        vulkan::destroy_image(device_, depth_);
        vulkan::destroy_image(device_, color_);
        vulkan::destroy_buffer(device_, vertices_);
        vulkan::destroy_buffer(device_, indices_);
        vulkan::destroy_buffer(device_, readback_);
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

void PilotRenderer::create_device(bool require_compute, bool require_sampleable_depth, bool require_brdf_lut)
{
    std::uint32_t count = 0;
    check(vkEnumeratePhysicalDevices(instance_, &count, nullptr), "vkEnumeratePhysicalDevices");
    std::vector<VkPhysicalDevice> devices(count);
    if (count != 0)
        check(vkEnumeratePhysicalDevices(instance_, &count, devices.data()), "vkEnumeratePhysicalDevices");
    devices.resize(count);

    int best_rank = -1;
    constexpr auto no_queue = std::numeric_limits<std::uint32_t>::max();
    const VkQueueFlags required_queue = VK_QUEUE_GRAPHICS_BIT | (require_compute ? VK_QUEUE_COMPUTE_BIT : 0);
    const VkFormatFeatureFlags color_features = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
        VK_FORMAT_FEATURE_TRANSFER_DST_BIT | (surface_ ? 0 : VK_FORMAT_FEATURE_TRANSFER_SRC_BIT);
    const VkFormatFeatureFlags depth_features = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
        (require_sampleable_depth ? VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT : 0);
    constexpr VkFormatFeatureFlags brdf_features = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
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
            !supports_format(candidate, depth_format, depth_features) ||
            (require_brdf_lut && !supports_format(candidate, brdf_format, brdf_features)))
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
            const bool graphics = (families[i].queueFlags & required_queue) == required_queue;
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

    if (!physical_ && require_brdf_lut)
        throw std::runtime_error("Reference IBL requires a suitable Vulkan 1.3 graphics device with filterable R16G16_SFLOAT");
    if (!physical_ && require_sampleable_depth)
        throw std::runtime_error(require_compute ?
            "HDR metering and shadow maps require Vulkan 1.3 with graphics, compute and sampled D32_SFLOAT depth" :
            "Shadow maps require a Vulkan 1.3 graphics device with sampled D32_SFLOAT depth");
    if (!physical_ && require_compute)
        throw std::runtime_error("HDR metering requires a Vulkan 1.3 graphics queue with compute support");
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

void PilotRenderer::create_frame_targets(VkImageUsageFlags color_usage)
{
    const VkExtent2D extent{size_.width, size_.height};
    vulkan::create_image(physical_, device_, color_, extent, color_format,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | color_usage, VK_IMAGE_ASPECT_COLOR_BIT);
    vulkan::create_image(physical_, device_, depth_, extent, depth_format,
        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
}

void PilotRenderer::create_local_light(const PointLight& light)
{
    const auto& cone = light.cone;
    const LocalLightUniform uniform{{light.position.x, light.position.y, light.position.z,
        static_cast<float>(light.intensity_cd * pilot_pre_exposure)},
        {light.color.x, light.color.y, light.color.z, cone.outer_cosine},
        {cone.direction.x, cone.direction.y, cone.direction.z, cone.inner_cosine},
        spot_shadow_ ? spot_shadow_->projection() : SpotShadowProjection{}};
    vulkan::create_host_buffer(physical_, device_, local_light_, sizeof(uniform), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    vulkan::upload_bytes(device_, local_light_, &uniform, sizeof(uniform));

    constexpr std::array bindings{
        VkDescriptorSetLayoutBinding{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        VkDescriptorSetLayoutBinding{1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
    };
    const std::uint32_t descriptor_count = spot_shadow_ ? 2 : 1;
    auto layout = structure<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    layout.bindingCount = descriptor_count;
    layout.pBindings = bindings.data();
    check(vkCreateDescriptorSetLayout(device_, &layout, nullptr, &local_light_layout_),
        "vkCreateDescriptorSetLayout (local light)");

    constexpr std::array sizes{
        VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1},
        VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1},
    };
    auto pool = structure<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    pool.maxSets = 1;
    pool.poolSizeCount = descriptor_count;
    pool.pPoolSizes = sizes.data();
    check(vkCreateDescriptorPool(device_, &pool, nullptr, &local_light_pool_), "vkCreateDescriptorPool (local light)");

    auto allocation = structure<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    allocation.descriptorPool = local_light_pool_;
    allocation.descriptorSetCount = 1;
    allocation.pSetLayouts = &local_light_layout_;
    check(vkAllocateDescriptorSets(device_, &allocation, &local_light_set_), "vkAllocateDescriptorSets (local light)");

    const VkDescriptorBufferInfo buffer{local_light_.handle, 0, sizeof(uniform)};
    const VkDescriptorImageInfo shadow_depth{VK_NULL_HANDLE,
        spot_shadow_ ? spot_shadow_->depth_view() : VK_NULL_HANDLE, vulkan::shadow_read_layout};
    std::array writes{
        structure<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET),
        structure<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET),
    };
    writes[0].dstSet = local_light_set_;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    writes[0].pBufferInfo = &buffer;
    writes[1].dstSet = local_light_set_;
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    writes[1].pImageInfo = &shadow_depth;
    vkUpdateDescriptorSets(device_, descriptor_count, writes.data(), 0, nullptr);
}

void PilotRenderer::create_pipeline(const std::filesystem::path& shader_directory)
{
    struct FragmentProgram
    {
        const char* filename;
        const char* entry;
    };
    constexpr std::array programs{
        FragmentProgram{"pilot.frag.spv", "PSMain"},
        FragmentProgram{"pilot-shadowed.frag.spv", "PSShadowed"},
        FragmentProgram{"pilot-spot-shadowed.frag.spv", "PSSpotShadowed"},
        FragmentProgram{"pilot-all-shadowed.frag.spv", "PSSunAndSpotShadowed"},
    };
    const auto& program = programs[(sun_shadow_ ? 1u : 0u) + (spot_shadow_ ? 2u : 0u)];
    vertex_shader_ = vulkan::load_shader(device_, shader_directory / "pilot.vert.spv");
    fragment_shader_ = vulkan::load_shader(device_, shader_directory / program.filename);

    const VkPushConstantRange constants{shader_stages, 0, sizeof(FrameConstants)};
    const std::array layouts{atmosphere_->descriptor_layout(), local_light_layout_,
        sun_shadow_ ? sun_shadow_->descriptor_layout() : VK_NULL_HANDLE};
    auto layout = structure<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    layout.setLayoutCount = sun_shadow_ ? 3 : 2;
    layout.pSetLayouts = layouts.data();
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &constants;
    check(vkCreatePipelineLayout(device_, &layout, nullptr, &layout_), "vkCreatePipelineLayout");

    pipeline_ = vulkan::create_mesh_pipeline(device_, vertex_shader_, fragment_shader_, program.entry, layout_,
        color_format, depth_format);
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

void PilotRenderer::record_scene(const FrameConstants& frame)
{
    if (sun_shadow_)
        sun_shadow_->record(command_, vertices_.handle, indices_.handle, index_count_, frame);
    atmosphere_->record_lookup_updates(command_, frame);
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

    auto color = structure<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    color.imageView = color_.view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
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
    const std::array descriptors{atmosphere_->descriptors(), local_light_set_,
        sun_shadow_ ? sun_shadow_->descriptors() : VK_NULL_HANDLE};
    vkCmdBindDescriptorSets(command_, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, sun_shadow_ ? 3 : 2,
        descriptors.data(), 0, nullptr);
    constexpr VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(command_, 0, 1, &vertices_.handle, &offset);
    vkCmdBindIndexBuffer(command_, indices_.handle, 0, VK_INDEX_TYPE_UINT32);
    vkCmdPushConstants(command_, layout_, shader_stages, 0, sizeof(frame), &frame);
    vkCmdDrawIndexed(command_, index_count_, 1, 0, 0, 0);
    atmosphere_->record_background(command_, frame);
    vkCmdEndRendering(command_);
}

void PilotRenderer::capture(const FrameConstants& frame)
{
    begin_frame_commands();
    record_scene(frame);
    vulkan::record_color_readback(command_, color_, readback_, {size_.width, size_.height});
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

ExposureMeasurement meter_hdr(std::span<const std::uint16_t> hdr, RenderSize size)
{
    ExposureMeasurement result;
    const auto region = metering_region(size);
    const double min_luminance = std::exp2(GAME_SA_HDR_MIN_LOG_LUMINANCE);
    for (auto y = region.top; y < region.top + region.height; ++y)
    {
        for (auto x = region.left; x < region.left + region.width; ++x)
        {
            const std::size_t offset = 4 * (static_cast<std::size_t>(y) * size.width + x);
            const double hdr_luminance = linear_srgb_luminance(std::max(half_to_float(hdr[offset]), 0.f),
                std::max(half_to_float(hdr[offset + 1]), 0.f), std::max(half_to_float(hdr[offset + 2]), 0.f));
            const double luminance = std::max(hdr_luminance / pilot_pre_exposure, min_luminance);
            const auto bin = static_cast<std::size_t>((std::log2(luminance) - GAME_SA_HDR_MIN_LOG_LUMINANCE) /
                GAME_SA_HDR_BIN_WIDTH);
            ++result.histogram[std::min(bin, result.histogram.size() - 1)];
        }
    }

    const auto samples = region.width * region.height;
    const auto trim = samples / GAME_SA_HDR_TAIL_DIVISOR;
    const auto last = samples - trim;
    std::uint32_t cumulative = 0;
    double sum = 0.0;
    for (std::size_t bin = 0; bin < result.histogram.size(); ++bin)
    {
        const auto begin = std::clamp(cumulative, trim, last);
        cumulative += result.histogram[bin];
        const auto end = std::clamp(cumulative, trim, last);
        sum += (end - begin) * (GAME_SA_HDR_MIN_LOG_LUMINANCE + (bin + 0.5) * GAME_SA_HDR_BIN_WIDTH);
    }
    const double log_luminance = sum / (samples - 2 * trim);
    result.luminance_cd_m2 = std::exp2(log_luminance);
    result.target_ev100 = std::clamp(log_luminance + GAME_SA_HDR_EV100_OFFSET, GAME_SA_HDR_MIN_EV100,
        GAME_SA_HDR_MAX_EV100);
    return result;
}

std::vector<std::uint16_t> PilotRenderer::read_hdr(std::size_t pixels) const
{
    std::vector<std::uint16_t> hdr(pixels * 4);
    const VkDeviceSize bytes = hdr.size() * sizeof(hdr.front());
    void* mapped = nullptr;
    check(vkMapMemory(device_, readback_.memory, 0, bytes, 0, &mapped), "vkMapMemory (readback)");
    std::memcpy(hdr.data(), mapped, static_cast<std::size_t>(bytes));
    vkUnmapMemory(device_, readback_.memory);
    return hdr;
}

std::optional<ExposureMeasurement> PilotRenderer::write_output(const std::filesystem::path& output,
    bool measure_exposure) const
{
    const std::size_t pixels = static_cast<std::size_t>(size_.width) * size_.height;
    const auto hdr = read_hdr(pixels);
    std::optional<ExposureMeasurement> exposure;
    if (measure_exposure)
        exposure = meter_hdr(hdr, size_);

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
    return exposure;
}

void PilotRenderer::load_brdf_lut(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input)
        throw std::runtime_error("Could not open the GGX BRDF table " + path.string());

    std::array<std::uint16_t, brdf_extent.width * brdf_extent.height * 2> coefficients;
    constexpr auto bytes = coefficients.size() * sizeof(std::uint16_t);
    if (!input.read(reinterpret_cast<char*>(coefficients.data()), bytes) ||
        input.peek() != std::char_traits<char>::eof() || input.bad())
        throw std::runtime_error("GGX BRDF table must contain exactly " + std::to_string(bytes) + " bytes");

    const auto* encoded = reinterpret_cast<const unsigned char*>(coefficients.data());
    for (std::size_t i = 0; i < coefficients.size(); ++i)
        coefficients[i] = static_cast<std::uint16_t>(encoded[2 * i] | (encoded[2 * i + 1] << 8));
    for (std::size_t i = 0; i < coefficients.size(); i += 2)
    {
        const auto a = coefficients[i];
        const auto b = coefficients[i + 1];
        // Binary16 encodings from zero through one are ordered and contain no NaNs.
        if (a > 0x3c00 || b > 0x3c00 || half_to_float(a) + half_to_float(b) > 1.0005f)
            throw std::runtime_error("Invalid GGX BRDF coefficients at texel " + std::to_string(i / 2));
    }
    vulkan::create_image(physical_, device_, brdf_lut_, brdf_extent, brdf_format,
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    vulkan::create_host_buffer(physical_, device_, brdf_staging_, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    vulkan::upload_bytes(device_, brdf_staging_, coefficients.data(), bytes);
}

VulkanPreview PilotRenderer::run(const Scene& scene, const FrameConstants& frame,
    const std::filesystem::path& shader_directory, const std::filesystem::path& output, bool measure_exposure,
    bool sun_shadows, bool spot_shadows, const ReferenceIbl& reference_ibl)
{
    const bool sun_shadowed = sun_shadows && has_direct_sunlight(frame);
    const bool spot_shadowed = spot_shadows && scene.point_light.intensity_cd > 0;
    const bool reference_ibl_enabled = !reference_ibl.brdf_lut.empty();
    if (!std::isfinite(reference_ibl.luminance_cd_m2) || reference_ibl.luminance_cd_m2 < 0 ||
        (reference_ibl.luminance_cd_m2 > 0 && !reference_ibl_enabled))
        throw std::invalid_argument("Reference IBL needs non-negative finite luminance and a GGX BRDF table");
    create_instance({});
    create_device(false, sun_shadowed || spot_shadowed, reference_ibl_enabled);
    if (reference_ibl_enabled)
        load_brdf_lut(reference_ibl.brdf_lut);
    create_frame_targets(VK_IMAGE_USAGE_TRANSFER_SRC_BIT);

    const auto readback_bytes = static_cast<VkDeviceSize>(size_.width) * size_.height * 4 * sizeof(std::uint16_t);
    vulkan::create_host_buffer(physical_, device_, readback_, readback_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    initialize_scene(scene, shader_directory, sun_shadowed, spot_shadowed);
    auto capture_frame = frame;
    capture_frame.reference_ibl_radiance = static_cast<float>(reference_ibl.luminance_cd_m2 * pilot_pre_exposure);
    capture(capture_frame);
    return {device_name(), write_output(output, measure_exposure)};
}

void write_sky_cube(std::span<std::uint16_t> hdr, const std::filesystem::path& output)
{
    auto* encoded = reinterpret_cast<unsigned char*>(hdr.data());
    for (std::size_t index = 0; index < hdr.size(); ++index)
    {
        const auto value = hdr[index];
        encoded[2 * index] = static_cast<unsigned char>(value & 255);
        encoded[2 * index + 1] = static_cast<unsigned char>(value >> 8);
    }
    if (!write_binary_atomic(output, std::as_bytes(hdr)))
        throw std::runtime_error("Could not write the HDR sky cube " + output.string());
}

void PilotRenderer::bake_sky_cube(const FrameConstants& frame, const std::filesystem::path& shader_directory,
    const std::filesystem::path& output)
{
    constexpr auto bytes = vulkan::sky_mip_bytes(0);
    constexpr auto pixels = bytes / (4 * sizeof(std::uint16_t));
    create_instance({});
    create_device();
    create_frame_commands();
    vulkan::create_host_buffer(physical_, device_, readback_, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    atmosphere_ = std::make_unique<vulkan::AtmospherePass>(device_);
    atmosphere_->create(physical_, shader_directory, color_format, depth_format, VK_NULL_HANDLE, true);

    begin_frame_commands();
    atmosphere_->record_upload(command_);
    atmosphere_->record_lookup_updates(command_, frame);
    atmosphere_->record_cube(command_, frame, readback_);
    submit();
    check(vkWaitForFences(device_, 1, &fence_, VK_TRUE, 30'000'000'000), "vkWaitForFences (sky cube)");
    submitted_ = false;
    atmosphere_->release_upload();

    auto hdr = read_hdr(pixels);
    write_sky_cube(hdr, output);
}

std::vector<std::uint16_t> read_sky_cube_base(const std::filesystem::path& path)
{
    constexpr auto bytes = vulkan::sky_mip_bytes(0);
    std::vector<std::uint16_t> hdr(bytes / sizeof(std::uint16_t));
    std::ifstream input(path, std::ios::binary);
    if (!input)
        throw std::runtime_error("Could not open the HDR sky cube " + path.string());
    if (!input.read(reinterpret_cast<char*>(hdr.data()), bytes) ||
        input.peek() != std::char_traits<char>::eof() || input.bad())
        throw std::runtime_error("HDR sky cube base must contain exactly " + std::to_string(bytes) + " bytes");

    const auto* encoded = reinterpret_cast<const unsigned char*>(hdr.data());
    for (std::size_t index = 0; index < hdr.size(); ++index)
        hdr[index] = static_cast<std::uint16_t>(encoded[2 * index] | (encoded[2 * index + 1] << 8));
    for (std::size_t index = 0; index < hdr.size(); index += 4)
    {
        const auto valid_radiance = [](std::uint16_t half) { return half < 0x7c00 || half == 0x8000; };
        if (!valid_radiance(hdr[index]) || !valid_radiance(hdr[index + 1]) || !valid_radiance(hdr[index + 2]) ||
            hdr[index + 3] != 0x3c00)
            throw std::runtime_error("Invalid linear HDR sky radiance or alpha at texel " + std::to_string(index / 4));
    }
    return hdr;
}

void PilotRenderer::prefilter_sky_cube(const std::filesystem::path& input, const std::filesystem::path& shader_directory,
    const std::filesystem::path& output)
{
    std::error_code error;
    if (std::filesystem::equivalent(input, output, error))
        throw std::invalid_argument("The input and output HDR sky cubes must be different files");
    auto hdr = read_sky_cube_base(input);
    constexpr auto filtered_bytes = vulkan::sky_mip_offset(vulkan::sky_cube_levels) - vulkan::sky_mip_bytes(0);
    constexpr auto filtered_pixels = filtered_bytes / (4 * sizeof(std::uint16_t));

    create_instance({});
    create_device();
    create_frame_commands();
    vulkan::create_host_buffer(physical_, device_, readback_, filtered_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    vertex_shader_ = vulkan::load_shader(device_, shader_directory / "sky.vert.spv");
    fragment_shader_ = vulkan::load_shader(device_, shader_directory / "sky-prefilter.frag.spv");
    sky_prefilter_ = std::make_unique<vulkan::SkyPrefilterPass>(device_);
    sky_prefilter_->create(physical_, vertex_shader_, fragment_shader_, hdr);
    begin_frame_commands();
    sky_prefilter_->record(command_, readback_);
    submit();
    check(vkWaitForFences(device_, 1, &fence_, VK_TRUE, 30'000'000'000), "vkWaitForFences (sky prefilter)");
    submitted_ = false;

    const auto mips = read_hdr(filtered_pixels);
    hdr.insert(hdr.end(), mips.begin(), mips.end());
    write_sky_cube(hdr, output);
}

void PilotRenderer::upload_scene(const Scene& scene)
{
    const auto vertex_bytes = scene.vertices.size() * sizeof(Vertex);
    const auto index_bytes = scene.indices.size() * sizeof(std::uint32_t);
    vulkan::create_host_buffer(physical_, device_, vertices_, vertex_bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    vulkan::create_host_buffer(physical_, device_, indices_, index_bytes, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    vulkan::upload_bytes(device_, vertices_, scene.vertices.data(), vertex_bytes);
    vulkan::upload_bytes(device_, indices_, scene.indices.data(), index_bytes);
    index_count_ = static_cast<std::uint32_t>(scene.indices.size());
}

void PilotRenderer::initialize_scene(const Scene& scene, const std::filesystem::path& shader_directory,
    bool sun_shadows, bool spot_shadows)
{
    if (spot_shadows)
    {
        spot_shadow_ = std::make_unique<vulkan::SpotShadowPass>(device_);
        spot_shadow_->create(physical_, depth_format, scene.point_light, shader_directory);
    }
    create_local_light(scene.point_light);
    upload_scene(scene);
    create_frame_commands();
    if (sun_shadows)
    {
        sun_shadow_ = std::make_unique<vulkan::SunShadowPass>(device_);
        sun_shadow_->create(physical_, depth_format, scene, shader_directory);
    }
    atmosphere_ = std::make_unique<vulkan::AtmospherePass>(device_);
    atmosphere_->create(physical_, shader_directory, color_format, depth_format, brdf_lut_.view);
    create_pipeline(shader_directory);

    begin_frame_commands();
    if (brdf_lut_.image)
        vulkan::record_sampled_color_upload(command_, brdf_staging_, brdf_lut_, brdf_extent);
    atmosphere_->record_upload(command_);
    // The spotlight and its casters are static for the lifetime of the scene.
    if (spot_shadow_)
        spot_shadow_->record(command_, vertices_.handle, indices_.handle, index_count_);
    submit();
    check(vkWaitForFences(device_, 1, &fence_, VK_TRUE, 30'000'000'000), "vkWaitForFences (scene initialization)");
    submitted_ = false;
    atmosphere_->release_upload();
    vulkan::destroy_buffer(device_, brdf_staging_);
}

std::string PilotRenderer::device_name() const
{
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical_, &properties);
    return properties.deviceName;
}

#if defined(GAME_SA_WITH_VULKAN_WINDOW)
void PilotRenderer::start_window(const Scene& scene, const std::filesystem::path& shader_directory,
    std::span<const char* const> extensions, const VulkanWindowRenderer::CreateSurface& create_surface,
    bool measure_exposure, bool auto_exposure, bool sun_shadows, bool spot_shadows)
{
    create_instance(extensions);
    surface_ = create_surface(instance_);
    if (!surface_)
        throw std::runtime_error("Vulkan platform did not create a surface");
    measure_exposure_ = measure_exposure;
    auto_exposure_ = auto_exposure;
    const bool spot_shadowed = spot_shadows && scene.point_light.intensity_cd > 0;
    create_device(measure_exposure || auto_exposure, sun_shadows || spot_shadowed);
    initialize_scene(scene, shader_directory, sun_shadows, spot_shadowed);
    const auto semaphore = structure<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
    check(vkCreateSemaphore(device_, &semaphore, nullptr, &image_ready_), "vkCreateSemaphore (acquire)");
    shader_directory_ = shader_directory;
    if (measure_exposure || auto_exposure)
    {
        exposure_meter_ = std::make_unique<vulkan::ExposurePass>(device_);
        exposure_meter_->create(physical_, shader_directory);
    }
    swapchain_ = std::make_unique<vulkan::Swapchain>(device_,
        auto_exposure ? exposure_meter_->result_buffer() : VK_NULL_HANDLE);
}

VulkanWindowFrame PilotRenderer::draw_window(const Camera& camera, RenderSize requested_size, double solar_hour,
    std::chrono::nanoseconds visible_time)
{
    VulkanWindowFrame frame;
    if (requested_size.width == 0 || requested_size.height == 0)
        return frame;

    check(vkWaitForFences(device_, 1, &fence_, VK_TRUE, 30'000'000'000), "vkWaitForFences");
    submitted_ = false;
    if (exposure_pending_)
    {
        frame.exposure = exposure_meter_->read();
        exposure_pending_ = false;
    }

    if (present_dirty_ || requested_size.width != requested_size_.width || requested_size.height != requested_size_.height)
    {
        // Wait for both queues before retiring the old swapchain and its per-image semaphores.
        check(vkDeviceWaitIdle(device_), "vkDeviceWaitIdle (resize)");
        present_dirty_ = true;
        if (!swapchain_->recreate(physical_, surface_, requested_size, family_, present_family_))
            return frame;
        const auto extent = swapchain_->extent();
        requested_size_ = requested_size;
        size_ = {extent.width, extent.height};
        vulkan::destroy_image(device_, depth_);
        vulkan::destroy_image(device_, color_);
        create_frame_targets(VK_IMAGE_USAGE_SAMPLED_BIT);
        swapchain_->set_hdr_source(color_.view, shader_directory_);
        if (exposure_meter_)
            exposure_meter_->set_hdr_source(color_.view);
        present_dirty_ = false;
        ++swapchain_generation_;
    }

    std::uint32_t image = 0;
    const auto acquired = swapchain_->acquire(image_ready_, image);
    if (acquired == VK_ERROR_OUT_OF_DATE_KHR)
    {
        present_dirty_ = true;
        return frame;
    }
    if (acquired == VK_TIMEOUT || acquired == VK_NOT_READY)
        return frame;
    if (acquired != VK_SUBOPTIMAL_KHR)
        check(acquired, "vkAcquireNextImageKHR");

    begin_frame_commands();
    record_scene(make_camera_frame(camera, size_, solar_hour));
    const bool report = measure_exposure_ && reported_generation_ != swapchain_generation_;
    const bool measure = auto_exposure_ || report;
    const auto readers = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
        (measure ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_2_NONE);
    const auto to_read = image_transition(color_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, readers, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    auto dependency = structure<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &to_read;
    vkCmdPipelineBarrier2(command_, &dependency);
    if (measure)
    {
        const float elapsed = auto_exposure_ ?
            std::chrono::duration<float>(visible_time - exposure_time_).count() : 0.f;
        exposure_meter_->record(command_, size_, elapsed, report);
    }
    swapchain_->record(command_, image);

    auto ready = structure<VkSemaphoreSubmitInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO);
    ready.semaphore = image_ready_;
    ready.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    auto done = structure<VkSemaphoreSubmitInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO);
    // Reacquiring this image orders the signal after the previous present wait on its semaphore.
    done.semaphore = swapchain_->render_finished(image);
    done.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    submit(&ready, &done);
    if (auto_exposure_)
        exposure_time_ = visible_time;
    if (report)
    {
        reported_generation_ = swapchain_generation_;
        exposure_pending_ = true;
    }

    const auto presented = swapchain_->present(present_queue_, image);
    if (presented != VK_ERROR_OUT_OF_DATE_KHR && presented != VK_SUBOPTIMAL_KHR)
        check(presented, "vkQueuePresentKHR");
    present_dirty_ = acquired == VK_SUBOPTIMAL_KHR || presented != VK_SUCCESS;
    frame.presented = presented != VK_ERROR_OUT_OF_DATE_KHR;
    return frame;
}
#endif
}

std::ostream& operator<<(std::ostream& stream, const ExposureMeasurement& measurement)
{
    stream << "HDR luminance " << measurement.luminance_cd_m2 << " cd/m^2, target EV100 "
        << measurement.target_ev100 << "\nHDR histogram";
    for (auto count : measurement.histogram)
        stream << ' ' << count;
    return stream << "\nHDR applied EV100 " << measurement.applied_ev100 << '\n';
}

VulkanPreview render_vulkan_preview(const Scene& scene, const FrameConstants& frame, RenderSize size,
    const std::filesystem::path& shader_directory, const std::filesystem::path& output, bool measure_exposure,
    bool sun_shadows, bool spot_shadows, const ReferenceIbl& reference_ibl)
{
    return PilotRenderer(size).run(scene, frame, shader_directory, output, measure_exposure, sun_shadows, spot_shadows,
        reference_ibl);
}

std::string bake_vulkan_sky_cube(const FrameConstants& frame, const std::filesystem::path& shader_directory,
    const std::filesystem::path& output)
{
    PilotRenderer renderer({vulkan::sky_cube_extent.width, vulkan::sky_cube_extent.height});
    renderer.bake_sky_cube(frame, shader_directory, output);
    return renderer.device_name();
}

std::string prefilter_vulkan_sky_cube(const std::filesystem::path& input, const std::filesystem::path& shader_directory,
    const std::filesystem::path& output)
{
    PilotRenderer renderer({vulkan::sky_cube_extent.width, vulkan::sky_cube_extent.height});
    renderer.prefilter_sky_cube(input, shader_directory, output);
    return renderer.device_name();
}

#if defined(GAME_SA_WITH_VULKAN_WINDOW)
struct VulkanWindowRenderer::Impl
{
    PilotRenderer renderer{{0, 0}};
};

VulkanWindowRenderer::VulkanWindowRenderer(const Scene& scene, const std::filesystem::path& shader_directory,
    std::span<const char* const> instance_extensions, const CreateSurface& create_surface,
    bool measure_exposure, bool auto_exposure, bool sun_shadows, bool spot_shadows)
    : impl_(std::make_unique<Impl>())
{
    impl_->renderer.start_window(scene, shader_directory, instance_extensions, create_surface, measure_exposure,
        auto_exposure, sun_shadows, spot_shadows);
}

VulkanWindowRenderer::~VulkanWindowRenderer() = default;

VulkanWindowFrame VulkanWindowRenderer::draw(const Camera& camera, RenderSize requested_size, double solar_hour,
    std::chrono::nanoseconds visible_time)
{
    return impl_->renderer.draw_window(camera, requested_size, solar_hour, visible_time);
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
