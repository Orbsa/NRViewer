#include "output/vulkan_renderer.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <format>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <vulkan/vulkan.h>
#include <vulkan/vulkan_wayland.h>

#include "log.h"
#include "shader_spv.h"

namespace nrviewer {

namespace {

constexpr std::uint32_t kMaxWidth = 4096;
constexpr std::uint32_t kMaxHeight = 2160;
constexpr VkDeviceSize kInputCapacity =
    VkDeviceSize(kMaxWidth) * kMaxHeight * 3;

std::string result_text(VkResult result) {
    return std::format("VkResult {}", static_cast<int>(result));
}

bool has_extension(const std::vector<VkExtensionProperties>& extensions,
                   const char* name) {
    for (const VkExtensionProperties& extension : extensions) {
        if (std::strcmp(extension.extensionName, name) == 0) return true;
    }
    return false;
}

std::uint32_t find_memory_type(VkPhysicalDevice physical, std::uint32_t bits,
                               VkMemoryPropertyFlags properties) {
    VkPhysicalDeviceMemoryProperties memory{};
    vkGetPhysicalDeviceMemoryProperties(physical, &memory);
    for (std::uint32_t index = 0; index < memory.memoryTypeCount; ++index) {
        if ((bits & (1u << index)) != 0 &&
            (memory.memoryTypes[index].propertyFlags & properties) == properties) {
            return index;
        }
    }
    return std::numeric_limits<std::uint32_t>::max();
}

VkShaderModule create_shader(VkDevice device, const unsigned char* data,
                             unsigned int length) {
    VkShaderModuleCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.codeSize = length;
    info.pCode = reinterpret_cast<const std::uint32_t*>(data);
    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device, &info, nullptr, &module) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return module;
}

}  // namespace

VulkanRenderer::VulkanRenderer() = default;

VulkanRenderer::~VulkanRenderer() { shutdown(); }

bool VulkanRenderer::create_instance(std::string& error) {
    std::uint32_t extension_count = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &extension_count, nullptr);
    std::vector<VkExtensionProperties> available(extension_count);
    vkEnumerateInstanceExtensionProperties(nullptr, &extension_count,
                                           available.data());

    std::vector<const char*> extensions = {
        VK_KHR_SURFACE_EXTENSION_NAME,
        "VK_KHR_wayland_surface",
    };
    if (has_extension(available, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME)) {
        extensions.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
    }

    VkApplicationInfo application{};
    application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    application.pApplicationName = "NRViewer";
    application.applicationVersion = VK_MAKE_API_VERSION(0, 0, 1, 0);
    application.pEngineName = "NRViewer";
    application.engineVersion = VK_MAKE_API_VERSION(0, 0, 1, 0);
    application.apiVersion = VK_API_VERSION_1_3;

    VkInstanceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &application;
    info.enabledExtensionCount = static_cast<std::uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();

    const VkResult result = vkCreateInstance(&info, nullptr, &instance_);
    if (result != VK_SUCCESS) {
        error = std::format("vkCreateInstance: {}", result_text(result));
        return false;
    }
    return true;
}

bool VulkanRenderer::create_device(wl_display* display, wl_surface* surface,
                                   std::string& error) {
    VkWaylandSurfaceCreateInfoKHR surface_info{};
    surface_info.sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR;
    surface_info.display = display;
    surface_info.surface = surface;
    VkResult result =
        vkCreateWaylandSurfaceKHR(instance_, &surface_info, nullptr, &surface_);
    if (result != VK_SUCCESS) {
        error = std::format("vkCreateWaylandSurfaceKHR: {}", result_text(result));
        return false;
    }

    std::uint32_t device_count = 0;
    vkEnumeratePhysicalDevices(instance_, &device_count, nullptr);
    if (device_count == 0) {
        error = "no Vulkan physical devices";
        return false;
    }
    std::vector<VkPhysicalDevice> devices(device_count);
    vkEnumeratePhysicalDevices(instance_, &device_count, devices.data());

    for (VkPhysicalDevice candidate : devices) {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(candidate, &properties);

        std::uint32_t family_count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &family_count, nullptr);
        std::vector<VkQueueFamilyProperties> families(family_count);
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &family_count,
                                                 families.data());
        for (std::uint32_t family = 0; family < family_count; ++family) {
            const VkQueueFlags required = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
            if ((families[family].queueFlags & required) != required) continue;
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(candidate, family, surface_,
                                                  &present);
            if (present != VK_TRUE) continue;
            if (physical_ == VK_NULL_HANDLE || properties.vendorID == 0x10de) {
                physical_ = candidate;
                queue_family_ = family;
            }
            if (properties.vendorID == 0x10de) break;
        }
        if (physical_ != VK_NULL_HANDLE &&
            properties.vendorID == 0x10de) {
            break;
        }
    }
    if (physical_ == VK_NULL_HANDLE) {
        error = "no Vulkan device with graphics+compute+present";
        return false;
    }

    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical_, &properties);

    std::uint32_t family_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical_, &family_count, nullptr);
    std::vector<VkQueueFamilyProperties> families(family_count);
    vkGetPhysicalDeviceQueueFamilyProperties(physical_, &family_count,
                                             families.data());
    optical_queue_family_ = UINT32_MAX;
    for (std::uint32_t family = 0; family < family_count; ++family) {
        if ((families[family].queueFlags & VK_QUEUE_OPTICAL_FLOW_BIT_NV) != 0) {
            optical_queue_family_ = family;
            break;
        }
    }

    std::uint32_t extension_count = 0;
    vkEnumerateDeviceExtensionProperties(physical_, nullptr, &extension_count,
                                         nullptr);
    std::vector<VkExtensionProperties> extensions(extension_count);
    vkEnumerateDeviceExtensionProperties(physical_, nullptr, &extension_count,
                                         extensions.data());
    std::vector<const char*> enabled_extensions = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    const auto enable = [&](const char* name, bool required) {
        if (has_extension(extensions, name)) {
            enabled_extensions.push_back(name);
            return true;
        }
        if (required) log::warn("vulkan: required extension {} is missing", name);
        return false;
    };
    enable(VK_EXT_HDR_METADATA_EXTENSION_NAME, false);
    enable(VK_NVX_BINARY_IMPORT_EXTENSION_NAME, true);
    enable(VK_NVX_IMAGE_VIEW_HANDLE_EXTENSION_NAME, true);
    enable(VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME, true);
    enable(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, false);
    enable(VK_KHR_MAINTENANCE_1_EXTENSION_NAME, false);
    enable(VK_KHR_MAINTENANCE_2_EXTENSION_NAME, false);
    enable(VK_KHR_MAINTENANCE_3_EXTENSION_NAME, false);
    enable(VK_KHR_MAINTENANCE_4_EXTENSION_NAME, false);
    enable(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, false);
    const bool optical_ext = enable(VK_NV_OPTICAL_FLOW_EXTENSION_NAME, false);
    const bool optical = optical_ext && optical_queue_family_ != UINT32_MAX;
    enable(VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME, false);
    enable(VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME, false);
    enable(VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME, false);
    enable(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME, false);

    VkPhysicalDeviceVulkan12Features features12{};
    features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    features12.bufferDeviceAddress = VK_TRUE;

    VkPhysicalDeviceVulkan13Features features13{};
    features13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    features13.dynamicRendering = VK_TRUE;
    features13.pNext = nullptr;

    VkPhysicalDeviceOpticalFlowFeaturesNV optical_features{};
    optical_features.sType =
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPTICAL_FLOW_FEATURES_NV;
    optical_features.opticalFlow = VK_TRUE;

    void* tail = nullptr;
    if (optical) {
        optical_features.pNext = tail;
        tail = &optical_features;
    }
    features13.pNext = tail;
    features12.pNext = &features13;

    VkPhysicalDeviceFeatures2 features2{};
    features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features2.pNext = &features12;
    vkGetPhysicalDeviceFeatures2(physical_, &features2);
    if (features13.dynamicRendering != VK_TRUE) {
        error = "Vulkan dynamic rendering is not supported";
        return false;
    }
    if (features12.bufferDeviceAddress != VK_TRUE) {
        log::warn("vulkan: bufferDeviceAddress is unavailable; DLSS-G will fail");
    }
    VkPhysicalDeviceFeatures core_features{};
    core_features.shaderStorageImageWriteWithoutFormat =
        features2.features.shaderStorageImageWriteWithoutFormat;
    if (core_features.shaderStorageImageWriteWithoutFormat != VK_TRUE) {
        log::warn("vulkan: shaderStorageImageWriteWithoutFormat is unavailable");
    }

    const float priority = 1.0f;
    std::array<VkDeviceQueueCreateInfo, 2> queues{};
    std::uint32_t queue_count = 1;
    queues[0].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queues[0].queueFamilyIndex = queue_family_;
    queues[0].queueCount = 1;
    queues[0].pQueuePriorities = &priority;
    if (optical && optical_queue_family_ != UINT32_MAX &&
        optical_queue_family_ != queue_family_) {
        queues[1].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queues[1].queueFamilyIndex = optical_queue_family_;
        queues[1].queueCount = 1;
        queues[1].pQueuePriorities = &priority;
        queue_count = 2;
    }

    VkDeviceCreateInfo device_info{};
    device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    device_info.pNext = &features12;
    device_info.pEnabledFeatures = &core_features;
    device_info.queueCreateInfoCount = queue_count;
    device_info.pQueueCreateInfos = queues.data();
    device_info.enabledExtensionCount =
        static_cast<std::uint32_t>(enabled_extensions.size());
    device_info.ppEnabledExtensionNames = enabled_extensions.data();

    result = vkCreateDevice(physical_, &device_info, nullptr, &device_);
    if (result != VK_SUCCESS) {
        error = std::format("vkCreateDevice: {}", result_text(result));
        return false;
    }
    vkGetDeviceQueue(device_, queue_family_, 0, &queue_);
    optical_queue_ = queue_;
    if (queue_count == 2) {
        vkGetDeviceQueue(device_, optical_queue_family_, 0, &optical_queue_);
    } else {
        optical_queue_ = queue_;
        optical_queue_family_ = queue_family_;
    }

    if (has_extension(extensions, VK_EXT_HDR_METADATA_EXTENSION_NAME)) {
        set_hdr_metadata_ = reinterpret_cast<PFN_vkSetHdrMetadataEXT>(
            vkGetDeviceProcAddr(device_, "vkSetHdrMetadataEXT"));
    }

    VkCommandPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = queue_family_;
    result = vkCreateCommandPool(device_, &pool_info, nullptr, &command_pool_);
    if (result != VK_SUCCESS) {
        error = std::format("vkCreateCommandPool: {}", result_text(result));
        return false;
    }

    VkCommandBufferAllocateInfo command_info{};
    command_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    command_info.commandPool = command_pool_;
    command_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command_info.commandBufferCount = 1;
    result = vkAllocateCommandBuffers(device_, &command_info, &command_buffer_);
    if (result != VK_SUCCESS) {
        error = std::format("vkAllocateCommandBuffers: {}", result_text(result));
        return false;
    }

    pool_info.queueFamilyIndex = optical ? optical_queue_family_ : queue_family_;
    result = vkCreateCommandPool(device_, &pool_info, nullptr, &optical_pool_);
    if (result != VK_SUCCESS) {
        error = std::format("vkCreateCommandPool(optical): {}", result_text(result));
        return false;
    }
    command_info.commandPool = optical_pool_;
    result = vkAllocateCommandBuffers(device_, &command_info,
                                      &optical_command_buffer_);
    if (result != VK_SUCCESS) {
        error = std::format("vkAllocateCommandBuffers(optical): {}",
                            result_text(result));
        return false;
    }
    if (!optical) optical_queue_family_ = UINT32_MAX;

    VkFenceCreateInfo fence_info{};
    fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    result = vkCreateFence(device_, &fence_info, nullptr, &fence_);
    if (result != VK_SUCCESS) {
        error = std::format("vkCreateFence: {}", result_text(result));
        return false;
    }
    result = vkCreateFence(device_, &fence_info, nullptr, &optical_fence_);
    if (result != VK_SUCCESS) {
        error = std::format("vkCreateFence(optical): {}", result_text(result));
        return false;
    }

    VkSemaphoreCreateInfo semaphore_info{};
    semaphore_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    result = vkCreateSemaphore(device_, &semaphore_info, nullptr, &acquire_semaphore_);
    if (result != VK_SUCCESS) {
        error = std::format("vkCreateSemaphore(acquire): {}", result_text(result));
        return false;
    }
    result = vkCreateSemaphore(device_, &semaphore_info, nullptr,
                               &flow_ready_semaphore_);
    if (result != VK_SUCCESS) {
        error = std::format("vkCreateSemaphore(flow ready): {}",
                            result_text(result));
        return false;
    }
    result = vkCreateSemaphore(device_, &semaphore_info, nullptr,
                               &flow_done_semaphore_);
    if (result != VK_SUCCESS) {
        error = std::format("vkCreateSemaphore(flow done): {}",
                            result_text(result));
        return false;
    }

    VkBufferCreateInfo buffer_info{};
    buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer_info.size = kInputCapacity;
    buffer_info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    result = vkCreateBuffer(device_, &buffer_info, nullptr, &input_buffer_);
    if (result != VK_SUCCESS) {
        error = std::format("vkCreateBuffer(input): {}", result_text(result));
        return false;
    }
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device_, input_buffer_, &requirements);
    VkMemoryAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = find_memory_type(
        physical_, requirements.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (allocate.memoryTypeIndex == std::numeric_limits<std::uint32_t>::max()) {
        error = "no host-visible memory type for input buffer";
        return false;
    }
    result = vkAllocateMemory(device_, &allocate, nullptr, &input_memory_);
    if (result != VK_SUCCESS) {
        error = std::format("vkAllocateMemory(input): {}", result_text(result));
        return false;
    }
    vkBindBufferMemory(device_, input_buffer_, input_memory_, 0);
    result = vkMapMemory(device_, input_memory_, 0, kInputCapacity, 0,
                         &input_mapped_);
    if (result != VK_SUCCESS) {
        error = std::format("vkMapMemory(input): {}", result_text(result));
        return false;
    }
    input_capacity_ = kInputCapacity;

    VkSamplerCreateInfo sampler_info{};
    sampler_info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sampler_info.magFilter = VK_FILTER_LINEAR;
    sampler_info.minFilter = VK_FILTER_LINEAR;
    sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sampler_info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler_info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler_info.maxLod = 0.0f;
    result = vkCreateSampler(device_, &sampler_info, nullptr, &sampler_);
    if (result != VK_SUCCESS) {
        error = std::format("vkCreateSampler: {}", result_text(result));
        return false;
    }

    VkDescriptorSetLayoutBinding compute_bindings[2]{};
    compute_bindings[0].binding = 0;
    compute_bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    compute_bindings[0].descriptorCount = 1;
    compute_bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    compute_bindings[1].binding = 1;
    compute_bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    compute_bindings[1].descriptorCount = 1;
    compute_bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

    VkDescriptorSetLayoutCreateInfo layout_info{};
    layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layout_info.bindingCount = 2;
    layout_info.pBindings = compute_bindings;
    result = vkCreateDescriptorSetLayout(device_, &layout_info, nullptr,
                                         &compute_layout_);
    if (result != VK_SUCCESS) {
        error = std::format("vkCreateDescriptorSetLayout(compute): {}",
                            result_text(result));
        return false;
    }

    VkDescriptorSetLayoutBinding present_binding{};
    present_binding.binding = 0;
    present_binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    present_binding.descriptorCount = 1;
    present_binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    layout_info.bindingCount = 1;
    layout_info.pBindings = &present_binding;
    result = vkCreateDescriptorSetLayout(device_, &layout_info, nullptr,
                                         &present_layout_);
    if (result != VK_SUCCESS) {
        error = std::format("vkCreateDescriptorSetLayout(present): {}",
                            result_text(result));
        return false;
    }

    VkDescriptorPoolSize sizes[] = {
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 5},
    };
    VkDescriptorPoolCreateInfo pool_create{};
    pool_create.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool_create.maxSets = 7;
    pool_create.poolSizeCount = 3;
    pool_create.pPoolSizes = sizes;
    result = vkCreateDescriptorPool(device_, &pool_create, nullptr,
                                    &descriptor_pool_);
    if (result != VK_SUCCESS) {
        error = std::format("vkCreateDescriptorPool: {}", result_text(result));
        return false;
    }

    VkDescriptorSetAllocateInfo set_info{};
    set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    set_info.descriptorPool = descriptor_pool_;
    set_info.descriptorSetCount = 2;
    const VkDescriptorSetLayout compute_layouts[2] = {compute_layout_,
                                                       compute_layout_};
    set_info.pSetLayouts = compute_layouts;
    result = vkAllocateDescriptorSets(device_, &set_info, compute_sets_);
    if (result != VK_SUCCESS) {
        error = std::format("vkAllocateDescriptorSets(compute): {}",
                            result_text(result));
        return false;
    }
    set_info.descriptorSetCount = 5;
    const VkDescriptorSetLayout present_layouts[5] = {
        present_layout_, present_layout_, present_layout_, present_layout_,
        present_layout_};
    set_info.pSetLayouts = present_layouts;
    result = vkAllocateDescriptorSets(device_, &set_info, present_sets_);
    if (result != VK_SUCCESS) {
        error = std::format("vkAllocateDescriptorSets(present): {}",
                            result_text(result));
        return false;
    }

    if (!create_compute_pipeline(error)) return false;

    log::info("vulkan: {} ({})", std::string_view(properties.deviceName),
              properties.vendorID == 0x10de ? "NVIDIA" : "other");
    log::info("vulkan: optical queue family={} (graphics={})",
              optical_queue_family_, queue_family_);
    return true;
}

bool VulkanRenderer::initialize(wl_display* display, wl_surface* surface,
                                bool want_hdr, bool enable_mfg,
                                std::string& error) {
    want_hdr_ = want_hdr;
    if (!create_instance(error)) return false;
    if (!create_device(display, surface, error)) return false;

    // VFG is the capture-path frame generator. The NGX/NVOF backend is not
    // initialized here: it requires engine depth/motion data that a capture
    // card cannot provide and produced visible artifacts on this content.
    mfg_requested_ = enable_mfg;
    if (enable_mfg) {
        log::info("mfg: NVIDIA VFG backend");
    }
    return true;
}

bool VulkanRenderer::create_compute_pipeline(std::string& error) {
    VkShaderModule shader =
        create_shader(device_, convert_comp, convert_comp_len);
    if (shader == VK_NULL_HANDLE) {
        error = "failed to create convert compute shader module";
        return false;
    }

    VkPushConstantRange range{};
    range.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    range.offset = 0;
    range.size = sizeof(std::uint32_t) * 5;

    VkPipelineLayoutCreateInfo layout_info{};
    layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &compute_layout_;
    layout_info.pushConstantRangeCount = 1;
    layout_info.pPushConstantRanges = &range;
    VkResult result = vkCreatePipelineLayout(device_, &layout_info, nullptr,
                                             &compute_pipeline_layout_);
    if (result != VK_SUCCESS) {
        vkDestroyShaderModule(device_, shader, nullptr);
        error = std::format("vkCreatePipelineLayout(compute): {}",
                            result_text(result));
        return false;
    }

    VkPipelineShaderStageCreateInfo stage{};
    stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    stage.module = shader;
    stage.pName = "main";

    VkComputePipelineCreateInfo pipeline_info{};
    pipeline_info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pipeline_info.stage = stage;
    pipeline_info.layout = compute_pipeline_layout_;
    result = vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pipeline_info,
                                      nullptr, &compute_pipeline_);
    vkDestroyShaderModule(device_, shader, nullptr);
    if (result != VK_SUCCESS) {
        error = std::format("vkCreateComputePipelines: {}", result_text(result));
        return false;
    }
    return true;
}

bool VulkanRenderer::create_present_pipeline(std::string& error) {
    VkShaderModule vertex =
        create_shader(device_, present_vert, present_vert_len);
    VkShaderModule fragment =
        create_shader(device_, present_frag, present_frag_len);
    if (vertex == VK_NULL_HANDLE || fragment == VK_NULL_HANDLE) {
        if (vertex != VK_NULL_HANDLE) vkDestroyShaderModule(device_, vertex, nullptr);
        if (fragment != VK_NULL_HANDLE) vkDestroyShaderModule(device_, fragment, nullptr);
        error = "failed to create present shader modules";
        return false;
    }

    VkPushConstantRange range{};
    range.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    range.offset = 0;
    range.size = sizeof(std::uint32_t) * 2 + sizeof(float);

    VkPipelineLayoutCreateInfo layout_info{};
    layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &present_layout_;
    layout_info.pushConstantRangeCount = 1;
    layout_info.pPushConstantRanges = &range;
    VkResult result = vkCreatePipelineLayout(device_, &layout_info, nullptr,
                                             &present_pipeline_layout_);
    if (result != VK_SUCCESS) {
        vkDestroyShaderModule(device_, vertex, nullptr);
        vkDestroyShaderModule(device_, fragment, nullptr);
        error = std::format("vkCreatePipelineLayout(present): {}",
                            result_text(result));
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertex;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment;
    stages[1].pName = "main";

    VkPipelineVertexInputStateCreateInfo vertex_input{};
    vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

    VkPipelineInputAssemblyStateCreateInfo input_assembly{};
    input_assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    input_assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo viewport_state{};
    viewport_state.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport_state.viewportCount = 1;
    viewport_state.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo multisample{};
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState attachment{};
    attachment.blendEnable = VK_FALSE;
    attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo blend{};
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = 1;
    blend.pAttachments = &attachment;

    const VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT,
                                             VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamic_states;

    VkPipelineRenderingCreateInfo rendering{};
    rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &swapchain_format_;

    VkGraphicsPipelineCreateInfo pipeline_info{};
    pipeline_info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipeline_info.pNext = &rendering;
    pipeline_info.stageCount = 2;
    pipeline_info.pStages = stages;
    pipeline_info.pVertexInputState = &vertex_input;
    pipeline_info.pInputAssemblyState = &input_assembly;
    pipeline_info.pViewportState = &viewport_state;
    pipeline_info.pRasterizationState = &raster;
    pipeline_info.pMultisampleState = &multisample;
    pipeline_info.pColorBlendState = &blend;
    pipeline_info.pDynamicState = &dynamic;
    pipeline_info.layout = present_pipeline_layout_;

    result = vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &pipeline_info,
                                       nullptr, &present_pipeline_);
    vkDestroyShaderModule(device_, vertex, nullptr);
    vkDestroyShaderModule(device_, fragment, nullptr);
    if (result != VK_SUCCESS) {
        error = std::format("vkCreateGraphicsPipelines: {}", result_text(result));
        return false;
    }
    return true;
}

void VulkanRenderer::destroy_present_pipeline() {
    if (present_pipeline_ != VK_NULL_HANDLE) {
        vkDestroyPipeline(device_, present_pipeline_, nullptr);
        present_pipeline_ = VK_NULL_HANDLE;
    }
    if (present_pipeline_layout_ != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(device_, present_pipeline_layout_, nullptr);
        present_pipeline_layout_ = VK_NULL_HANDLE;
    }
}

bool VulkanRenderer::create_swapchain(std::uint32_t width, std::uint32_t height,
                                      std::string& error) {
    vkDeviceWaitIdle(device_);
    destroy_swapchain();

    VkSurfaceCapabilitiesKHR capabilities{};
    VkResult result =
        vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &capabilities);
    if (result != VK_SUCCESS) {
        error = std::format("vkGetPhysicalDeviceSurfaceCapabilitiesKHR: {}",
                            result_text(result));
        return false;
    }

    std::uint32_t format_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &format_count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(format_count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &format_count,
                                         formats.data());

    std::uint32_t present_count = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical_, surface_, &present_count,
                                               nullptr);
    std::vector<VkPresentModeKHR> present_modes(present_count);
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical_, surface_, &present_count,
                                               present_modes.data());

    VkSurfaceFormatKHR selected{};
    bool found = false;
    hdr_output_ = false;
    if (want_hdr_) {
        for (const VkSurfaceFormatKHR& format : formats) {
            if (format.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 &&
                format.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT) {
                selected = format;
                hdr_output_ = true;
                found = true;
                break;
            }
        }
    }
    if (!found) {
        for (const VkSurfaceFormatKHR& format : formats) {
            if (format.format == VK_FORMAT_B8G8R8A8_UNORM &&
                format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
                selected = format;
                found = true;
                break;
            }
        }
    }
    if (!found && !formats.empty()) {
        selected = formats.front();
        found = true;
    }
    if (!found) {
        error = "surface has no formats";
        return false;
    }

    VkExtent2D extent{};
    if (capabilities.currentExtent.width !=
        std::numeric_limits<std::uint32_t>::max()) {
        extent = capabilities.currentExtent;
    } else {
        extent.width = std::clamp(width, capabilities.minImageExtent.width,
                                  capabilities.maxImageExtent.width);
        extent.height = std::clamp(height, capabilities.minImageExtent.height,
                                   capabilities.maxImageExtent.height);
    }
    if (extent.width == 0 || extent.height == 0) {
        extent = {3840, 2160};
    }

    VkPresentModeKHR present_mode = VK_PRESENT_MODE_FIFO_KHR;
    for (VkPresentModeKHR mode : present_modes) {
        if (mode == VK_PRESENT_MODE_MAILBOX_KHR) {
            present_mode = mode;
            break;
        }
    }

    VkCompositeAlphaFlagBitsKHR composite = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if ((capabilities.supportedCompositeAlpha & composite) == 0) {
        composite = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    }

    std::uint32_t image_count = capabilities.minImageCount + 1;
    if (capabilities.maxImageCount > 0 && image_count > capabilities.maxImageCount) {
        image_count = capabilities.maxImageCount;
    }

    VkSwapchainCreateInfoKHR create{};
    create.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    create.surface = surface_;
    create.minImageCount = image_count;
    create.imageFormat = selected.format;
    create.imageColorSpace = selected.colorSpace;
    create.imageExtent = extent;
    create.imageArrayLayers = 1;
    create.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    create.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    create.preTransform = capabilities.currentTransform;
    create.compositeAlpha = composite;
    create.presentMode = present_mode;
    create.clipped = VK_TRUE;
    create.oldSwapchain = VK_NULL_HANDLE;

    result = vkCreateSwapchainKHR(device_, &create, nullptr, &swapchain_);
    if (result != VK_SUCCESS) {
        error = std::format("vkCreateSwapchainKHR: {}", result_text(result));
        return false;
    }

    std::uint32_t image_total = 0;
    vkGetSwapchainImagesKHR(device_, swapchain_, &image_total, nullptr);
    swapchain_images_.resize(image_total);
    vkGetSwapchainImagesKHR(device_, swapchain_, &image_total, swapchain_images_.data());
    swapchain_views_.resize(image_total);
    for (std::uint32_t index = 0; index < image_total; ++index) {
        VkImageViewCreateInfo view{};
        view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view.image = swapchain_images_[index];
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = selected.format;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        result = vkCreateImageView(device_, &view, nullptr, &swapchain_views_[index]);
        if (result != VK_SUCCESS) {
            error = std::format("vkCreateImageView(swapchain): {}",
                                result_text(result));
            return false;
        }
    }

    VkSemaphoreCreateInfo semaphore_info{};
    semaphore_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    render_semaphores_.resize(image_total, VK_NULL_HANDLE);
    for (std::uint32_t index = 0; index < image_total; ++index) {
        result = vkCreateSemaphore(device_, &semaphore_info, nullptr,
                                   &render_semaphores_[index]);
        if (result != VK_SUCCESS) {
            error = std::format("vkCreateSemaphore(render {}): {}", index,
                                result_text(result));
            return false;
        }
    }

    swapchain_format_ = selected.format;
    extent_ = extent;
    if (!create_present_pipeline(error)) return false;
    log::info("swapchain: {}x{} format={} colorspace={} present={} hdr={}",
              extent.width, extent.height, static_cast<int>(selected.format),
              static_cast<int>(selected.colorSpace), static_cast<int>(present_mode),
              hdr_output_);
    if (hdr_output_) set_hdr_metadata();
    swapchain_dirty_ = false;
    return true;
}

bool VulkanRenderer::set_hdr_metadata() {
    if (set_hdr_metadata_ == nullptr || swapchain_ == VK_NULL_HANDLE) return false;
    VkHdrMetadataEXT metadata{};
    metadata.sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT;
    metadata.displayPrimaryRed = {0.708f, 0.292f};
    metadata.displayPrimaryGreen = {0.170f, 0.797f};
    metadata.displayPrimaryBlue = {0.131f, 0.046f};
    metadata.whitePoint = {0.3127f, 0.3290f};
    metadata.maxLuminance = 1000.0f;
    metadata.minLuminance = 0.0001f;
    metadata.maxContentLightLevel = 1000.0f;
    metadata.maxFrameAverageLightLevel = 400.0f;
    set_hdr_metadata_(device_, 1, &swapchain_, &metadata);
    return true;
}

void VulkanRenderer::destroy_swapchain() {
    for (VkSemaphore semaphore : render_semaphores_) {
        if (semaphore != VK_NULL_HANDLE) {
            vkDestroySemaphore(device_, semaphore, nullptr);
        }
    }
    render_semaphores_.clear();
    for (VkImageView view : swapchain_views_) {
        if (view != VK_NULL_HANDLE) vkDestroyImageView(device_, view, nullptr);
    }
    swapchain_views_.clear();
    swapchain_images_.clear();
    if (swapchain_ != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(device_, swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
    }
    destroy_present_pipeline();
}

bool VulkanRenderer::resize(std::uint32_t width, std::uint32_t height,
                            std::string& error) {
    if (device_ == VK_NULL_HANDLE) {
        error = "Vulkan device is not initialized";
        return false;
    }
    if (width == 0 || height == 0) return true;
    return create_swapchain(width, height, error);
}

bool VulkanRenderer::create_image(Image2D& out, VkFormat format,
                                  std::uint32_t width, std::uint32_t height,
                                  VkImageUsageFlags usage, VkFormat view_format,
                                  bool optical_flow, bool concurrent,
                                  bool mutable_format, std::string& error) {
    VkOpticalFlowImageFormatInfoNV flow_info{};
    flow_info.sType = VK_STRUCTURE_TYPE_OPTICAL_FLOW_IMAGE_FORMAT_INFO_NV;
    flow_info.usage = optical_flow ? VK_OPTICAL_FLOW_USAGE_INPUT_BIT_NV
                                   : VK_OPTICAL_FLOW_USAGE_OUTPUT_BIT_NV;

    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    if (concurrent) info.pNext = &flow_info;
    info.imageType = VK_IMAGE_TYPE_2D;
    if (mutable_format) info.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    info.format = format;
    info.extent = {width, height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    const std::uint32_t queue_families[2] = {queue_family_,
                                             optical_queue_family_};
    info.sharingMode = concurrent ? VK_SHARING_MODE_CONCURRENT
                                  : VK_SHARING_MODE_EXCLUSIVE;
    info.queueFamilyIndexCount = concurrent ? 2u : 0u;
    info.pQueueFamilyIndices = concurrent ? queue_families : nullptr;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkResult result = vkCreateImage(device_, &info, nullptr, &out.image);
    if (result != VK_SUCCESS) {
        error = std::format("vkCreateImage: {}", result_text(result));
        return false;
    }
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device_, out.image, &requirements);
    VkMemoryAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = find_memory_type(
        physical_, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (allocate.memoryTypeIndex == std::numeric_limits<std::uint32_t>::max()) {
        error = "no device-local memory type for image";
        return false;
    }
    result = vkAllocateMemory(device_, &allocate, nullptr, &out.memory);
    if (result != VK_SUCCESS) {
        error = std::format("vkAllocateMemory(image): {}", result_text(result));
        return false;
    }
    vkBindImageMemory(device_, out.image, out.memory, 0);

    VkImageViewCreateInfo view{};
    view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view.image = out.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = view_format;
    view.subresourceRange = {
        (format == VK_FORMAT_D32_SFLOAT ? VK_IMAGE_ASPECT_DEPTH_BIT
                                        : VK_IMAGE_ASPECT_COLOR_BIT),
        0, 1, 0, 1};
    result = vkCreateImageView(device_, &view, nullptr, &out.view);
    if (result != VK_SUCCESS) {
        error = std::format("vkCreateImageView: {}", result_text(result));
        return false;
    }
    return true;
}

void VulkanRenderer::destroy_images() {
    const auto destroy = [&](Image2D& image) {
        if (image.view != VK_NULL_HANDLE) {
            vkDestroyImageView(device_, image.view, nullptr);
            image.view = VK_NULL_HANDLE;
        }
        if (image.image != VK_NULL_HANDLE) {
            vkDestroyImage(device_, image.image, nullptr);
            image.image = VK_NULL_HANDLE;
        }
        if (image.memory != VK_NULL_HANDLE) {
            vkFreeMemory(device_, image.memory, nullptr);
            image.memory = VK_NULL_HANDLE;
        }
    };
    for (Image2D& image : color_images_) destroy(image);
    for (Image2D& image : generated_images_) destroy(image);
    for (Image2D& image : flow_input_images_) destroy(image);
    destroy(mvec_image_);
    destroy(depth_image_);
    if (flow_raw_uint_view_ != VK_NULL_HANDLE) {
        vkDestroyImageView(device_, flow_raw_uint_view_, nullptr);
        flow_raw_uint_view_ = VK_NULL_HANDLE;
    }
    destroy(flow_raw_image_);
    destroy(vfg_image_);
    if (vfg_staging_mapped_ != nullptr && vfg_staging_memory_ != VK_NULL_HANDLE) {
        vkUnmapMemory(device_, vfg_staging_memory_);
        vfg_staging_mapped_ = nullptr;
    }
    if (vfg_staging_ != VK_NULL_HANDLE) {
        vkDestroyBuffer(device_, vfg_staging_, nullptr);
        vfg_staging_ = VK_NULL_HANDLE;
    }
    if (vfg_staging_memory_ != VK_NULL_HANDLE) {
        vkFreeMemory(device_, vfg_staging_memory_, nullptr);
        vfg_staging_memory_ = VK_NULL_HANDLE;
    }
    vfg_staging_size_ = 0;
    vfg_available_ = false;
    vfg_image_initialized_ = false;
    for (VkImageView& view : present_views_) view = VK_NULL_HANDLE;
    mfg_images_ = {};
    image_width_ = 0;
    image_height_ = 0;
    has_previous_ = false;
}

bool VulkanRenderer::ensure_images(std::uint32_t width, std::uint32_t height,
                                   std::string& error) {
    if (width == 0 || height == 0) {
        error = "output image extent is zero";
        return false;
    }
    if (image_width_ == width && image_height_ == height &&
        color_images_[0].image != VK_NULL_HANDLE) {
        return true;
    }
    vkDeviceWaitIdle(device_);
    destroy_images();
    image_width_ = width;
    image_height_ = height;
    color_index_ = 0;
    next_color_index_ = 1;

    const VkImageUsageFlags color_usage =
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    for (std::uint32_t i = 0; i < 2; ++i) {
        if (!create_image(color_images_[i], VK_FORMAT_R16G16B16A16_SFLOAT,
                          width, height, color_usage,
                          VK_FORMAT_R16G16B16A16_SFLOAT, false, false, false,
                          error)) {
            return false;
        }
    }

    if (mfg_supported_) {
        frame_generator_.select_flow(width, height);
        if (frame_generator_.flow_available()) {
            VkImageUsageFlags flow_usage = VK_IMAGE_USAGE_STORAGE_BIT |
                                           VK_IMAGE_USAGE_SAMPLED_BIT |
                                           VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            for (std::uint32_t i = 0; i < 2; ++i) {
                if (!create_image(flow_input_images_[i],
                                  frame_generator_.flow_input_format(), width,
                                  height, flow_usage,
                                  frame_generator_.flow_input_format(), true,
                                  true, false, error)) {
                    return false;
                }
            }
            if (!create_image(flow_raw_image_, frame_generator_.flow_format(),
                              width / frame_generator_.flow_grid(),
                              height / frame_generator_.flow_grid(),
                              flow_usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                              frame_generator_.flow_format(), false, true,
                              true, error)) {
                return false;
            }
            VkImageViewCreateInfo view{};
            view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            view.image = flow_raw_image_.image;
            view.viewType = VK_IMAGE_VIEW_TYPE_2D;
            view.format = VK_FORMAT_R16G16_UINT;
            view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            if (vkCreateImageView(device_, &view, nullptr,
                                  &flow_raw_uint_view_) != VK_SUCCESS) {
                error = "failed to create NVOF raw uint view";
                return false;
            }
        }

        const VkImageUsageFlags generated_usage =
            VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        for (std::uint32_t i = 0; i < 2; ++i) {
            if (!create_image(generated_images_[i],
                              VK_FORMAT_R16G16B16A16_SFLOAT, width, height,
                              generated_usage,
                              VK_FORMAT_R16G16B16A16_SFLOAT, false, false,
                              false, error)) {
                return false;
            }
        }
        const VkImageUsageFlags mvec_usage =
            VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
            VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (!create_image(mvec_image_, VK_FORMAT_R16G16_SFLOAT, width, height,
                          mvec_usage, VK_FORMAT_R16G16_SFLOAT, false, false,
                          false, error)) {
            return false;
        }
        const VkImageUsageFlags depth_usage =
            VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (!create_image(depth_image_, VK_FORMAT_D32_SFLOAT, width, height,
                          depth_usage, VK_FORMAT_D32_SFLOAT, false, false,
                          false, error)) {
            return false;
        }

        mfg_images_.width = width;
        mfg_images_.height = height;
        mfg_images_.color_format = VK_FORMAT_R16G16B16A16_SFLOAT;
        for (std::uint32_t i = 0; i < 2; ++i) {
            mfg_images_.color[i] = color_images_[i].image;
            mfg_images_.color_view[i] = color_images_[i].view;
            mfg_images_.generated[i] = generated_images_[i].image;
            mfg_images_.generated_view[i] = generated_images_[i].view;
            mfg_images_.flow_input[i] = flow_input_images_[i].image;
            mfg_images_.flow_input_view[i] = flow_input_images_[i].view;
        }
        mfg_images_.mvec = mvec_image_.image;
        mfg_images_.mvec_view = mvec_image_.view;
        mfg_images_.depth = depth_image_.image;
        mfg_images_.depth_view = depth_image_.view;
        mfg_images_.flow_raw = flow_raw_image_.image;
        mfg_images_.flow_raw_view = flow_raw_image_.view;
        mfg_images_.flow_raw_uint_view = flow_raw_uint_view_;
        mfg_images_.flow_width = width / frame_generator_.flow_grid();
        mfg_images_.flow_height = height / frame_generator_.flow_grid();
    }

    // VFG is a CUDA-side video interpolator. Its input/output are staged
    // through pinned host memory, then uploaded into this sampled image.
    if (mfg_requested_ && !vfg_available_) {
        std::string vfg_error;
        if (vfg_.initialize(width, height, hdr_output_, vfg_error)) {
            vfg_hdr_ = hdr_output_;
            vfg_format_ = vfg_hdr_ ? VK_FORMAT_A2B10G10R10_UNORM_PACK32
                                   : VK_FORMAT_B8G8R8A8_UNORM;
            if (!create_image(vfg_image_, vfg_format_, width, height,
                              VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                  VK_IMAGE_USAGE_SAMPLED_BIT,
                              vfg_format_, false, false, false, error)) {
                return false;
            }
            VkBufferCreateInfo staging_info{};
            staging_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            staging_info.size = static_cast<VkDeviceSize>(width) * height * 4;
            staging_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
            staging_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            if (vkCreateBuffer(device_, &staging_info, nullptr,
                               &vfg_staging_) != VK_SUCCESS) {
                error = "vkCreateBuffer(vfg staging) failed";
                return false;
            }
            VkMemoryRequirements requirements{};
            vkGetBufferMemoryRequirements(device_, vfg_staging_, &requirements);
            VkMemoryAllocateInfo allocation{};
            allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            allocation.allocationSize = requirements.size;
            allocation.memoryTypeIndex = find_memory_type(
                physical_, requirements.memoryTypeBits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            if (allocation.memoryTypeIndex ==
                std::numeric_limits<std::uint32_t>::max()) {
                error = "no host-visible memory type for VFG staging";
                return false;
            }
            if (vkAllocateMemory(device_, &allocation, nullptr,
                                 &vfg_staging_memory_) != VK_SUCCESS ||
                vkBindBufferMemory(device_, vfg_staging_, vfg_staging_memory_, 0) !=
                    VK_SUCCESS ||
                vkMapMemory(device_, vfg_staging_memory_, 0, VK_WHOLE_SIZE, 0,
                            &vfg_staging_mapped_) != VK_SUCCESS) {
                error = "VFG staging allocation failed";
                return false;
            }
            vfg_staging_size_ = staging_info.size;
            vfg_available_ = true;
            log::info("vfg: engine ready {}x{} {} mode=medium",
                      width, height, vfg_hdr_ ? "RGB10A2" : "BGRA8");
        } else {
            log::warn("vfg: unavailable: {}", vfg_error);
        }
    }

    VkDescriptorBufferInfo buffer_info{};
    buffer_info.buffer = input_buffer_;
    buffer_info.offset = 0;
    buffer_info.range = VK_WHOLE_SIZE;
    for (std::uint32_t i = 0; i < 2; ++i) {
        VkDescriptorImageInfo image_info{};
        image_info.imageView = color_images_[i].view;
        image_info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        VkWriteDescriptorSet writes[2]{};
        writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[0].dstSet = compute_sets_[i];
        writes[0].dstBinding = 0;
        writes[0].descriptorCount = 1;
        writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[0].pBufferInfo = &buffer_info;
        writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[1].dstSet = compute_sets_[i];
        writes[1].dstBinding = 1;
        writes[1].descriptorCount = 1;
        writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        writes[1].pImageInfo = &image_info;
        vkUpdateDescriptorSets(device_, 2, writes, 0, nullptr);

        VkDescriptorImageInfo present_info{};
        present_info.sampler = sampler_;
        present_info.imageView = color_images_[i].view;
        present_info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        VkWriteDescriptorSet present_write{};
        present_write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        present_write.dstSet = present_sets_[i];
        present_write.dstBinding = 0;
        present_write.descriptorCount = 1;
        present_write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        present_write.pImageInfo = &present_info;
        vkUpdateDescriptorSets(device_, 1, &present_write, 0, nullptr);
        present_views_[i] = color_images_[i].view;
    }
    for (std::uint32_t i = 0; i < 2; ++i) {
        if (generated_images_[i].view == VK_NULL_HANDLE) continue;
        VkDescriptorImageInfo present_info{};
        present_info.sampler = sampler_;
        present_info.imageView = generated_images_[i].view;
        present_info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        VkWriteDescriptorSet present_write{};
        present_write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        present_write.dstSet = present_sets_[2 + i];
        present_write.dstBinding = 0;
        present_write.descriptorCount = 1;
        present_write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        present_write.pImageInfo = &present_info;
        vkUpdateDescriptorSets(device_, 1, &present_write, 0, nullptr);
        present_views_[2 + i] = generated_images_[i].view;
    }
    if (vfg_image_.view != VK_NULL_HANDLE) {
        VkDescriptorImageInfo info{};
        info.sampler = sampler_;
        info.imageView = vfg_image_.view;
        info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = present_sets_[4];
        write.dstBinding = 0;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &info;
        vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
        present_views_[4] = vfg_image_.view;
    }

    VkResult result = vkResetFences(device_, 1, &fence_);
    if (result != VK_SUCCESS) {
        error = std::format("vkResetFences: {}", result_text(result));
        return false;
    }
    result = vkResetCommandBuffer(command_buffer_, 0);
    if (result != VK_SUCCESS) {
        error = std::format("vkResetCommandBuffer: {}", result_text(result));
        return false;
    }
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(command_buffer_, &begin);

    const auto to_general = [&](VkImage image, VkImageAspectFlags aspect) {
        VkImageMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image;
        barrier.subresourceRange = {aspect, 0, 1, 0, 1};
        barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT |
                                VK_ACCESS_MEMORY_WRITE_BIT;
        vkCmdPipelineBarrier(command_buffer_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr,
                             0, nullptr, 1, &barrier);
    };
    for (const Image2D& image : color_images_) {
        to_general(image.image, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    for (const Image2D& image : generated_images_) {
        if (image.image != VK_NULL_HANDLE)
            to_general(image.image, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    for (const Image2D& image : flow_input_images_) {
        if (image.image != VK_NULL_HANDLE)
            to_general(image.image, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    if (flow_raw_image_.image != VK_NULL_HANDLE)
        to_general(flow_raw_image_.image, VK_IMAGE_ASPECT_COLOR_BIT);
    if (mvec_image_.image != VK_NULL_HANDLE)
        to_general(mvec_image_.image, VK_IMAGE_ASPECT_COLOR_BIT);
    if (depth_image_.image != VK_NULL_HANDLE)
        to_general(depth_image_.image, VK_IMAGE_ASPECT_DEPTH_BIT);
    if (vfg_image_.image != VK_NULL_HANDLE)
        to_general(vfg_image_.image, VK_IMAGE_ASPECT_COLOR_BIT);

    if (mfg_supported_) {
        if (!frame_generator_.configure(mfg_images_, command_buffer_, error)) {
            log::warn("mfg: {}", error);
            mfg_supported_ = false;
            mfg_available_ = false;
            mfg_mode_ = 0;
            mfg_max_mode_ = 0;
        }
    }

    vkEndCommandBuffer(command_buffer_);
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command_buffer_;
    result = vkQueueSubmit(queue_, 1, &submit, fence_);
    if (result != VK_SUCCESS) {
        error = std::format("vkQueueSubmit(init): {}", result_text(result));
        return false;
    }
    result = vkWaitForFences(device_, 1, &fence_, VK_TRUE,
                             std::numeric_limits<std::uint64_t>::max());
    if (result != VK_SUCCESS) {
        error = std::format("vkWaitForFences(init): {}", result_text(result));
        return false;
    }

    if (vfg_available_) {
        mfg_supported_ = true;
        mfg_available_ = true;
        mfg_max_mode_ = vfg_.max_multiplier() - 1;
    } else {
        mfg_available_ = mfg_supported_ && frame_generator_.available();
        mfg_max_mode_ = mfg_available_
                            ? static_cast<int>(std::min<std::uint32_t>(
                                  2, frame_generator_.max_multiplier() - 1))
                            : 0;
    }
    if (mfg_mode_ > mfg_max_mode_) mfg_mode_ = mfg_max_mode_;
    has_previous_ = false;
    return true;
}

VkDescriptorSet VulkanRenderer::present_set_for(VkImageView view) const {
    for (std::uint32_t i = 0; i < 5; ++i) {
        if (present_views_[i] == view) return present_sets_[i];
    }
    return VK_NULL_HANDLE;
}

void VulkanRenderer::set_mfg_mode(int mode) {
    if (mode < 0) mode = 0;
    if (mode > mfg_max_mode_) mode = mfg_max_mode_;
    if (mode == mfg_mode_) return;
    mfg_mode_ = mode;
    frame_generator_.reset_history();
    vfg_.reset();
    has_previous_ = false;
}

bool VulkanRenderer::present_image(VkImageView view, std::uint32_t source_mode,
                                   std::string& error) {
    const VkDescriptorSet set = present_set_for(view);
    if (set == VK_NULL_HANDLE) {
        error = "no present descriptor set for image";
        return false;
    }
    VkResult result = vkWaitForFences(device_, 1, &fence_, VK_TRUE,
                                      std::numeric_limits<std::uint64_t>::max());
    if (result != VK_SUCCESS) {
        error = std::format("vkWaitForFences(present): {}", result_text(result));
        return false;
    }

    std::uint32_t image_index = 0;
    result = vkAcquireNextImageKHR(device_, swapchain_,
                                   std::numeric_limits<std::uint64_t>::max(),
                                   acquire_semaphore_, VK_NULL_HANDLE, &image_index);
    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        swapchain_dirty_ = true;
        return true;
    }
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
        error = std::format("vkAcquireNextImageKHR: {}", result_text(result));
        return false;
    }
    vkResetFences(device_, 1, &fence_);

    result = vkResetCommandBuffer(command_buffer_, 0);
    if (result != VK_SUCCESS) {
        error = std::format("vkResetCommandBuffer: {}", result_text(result));
        return false;
    }
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(command_buffer_, &begin);

    VkImageMemoryBarrier acquire_barrier{};
    acquire_barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    acquire_barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    acquire_barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    acquire_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    acquire_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    acquire_barrier.image = swapchain_images_[image_index];
    acquire_barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    acquire_barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    vkCmdPipelineBarrier(command_buffer_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0,
                         nullptr, 0, nullptr, 1, &acquire_barrier);

    VkImageMemoryBarrier source_barrier{};
    source_barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    source_barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    source_barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    source_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    source_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    source_barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    source_barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    source_barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    for (std::uint32_t i = 0; i < 5; ++i) {
        if (present_views_[i] != view) continue;
        source_barrier.image = i < 2 ? color_images_[i].image
                              : i < 4 ? generated_images_[i - 2].image
                                      : vfg_image_.image;
        vkCmdPipelineBarrier(command_buffer_,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr,
                             0, nullptr, 1, &source_barrier);
        break;
    }

    VkRenderingAttachmentInfo color{};
    color.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    color.imageView = swapchain_views_[image_index];
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkClearValue clear{};
    clear.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
    color.clearValue = clear;
    VkRenderingInfo rendering{};
    rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    rendering.renderArea = {{0, 0}, extent_};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color;
    vkCmdBeginRendering(command_buffer_, &rendering);

    VkViewport viewport{0.0f, 0.0f, static_cast<float>(extent_.width),
                        static_cast<float>(extent_.height), 0.0f, 1.0f};
    VkRect2D scissor{{0, 0}, extent_};
    vkCmdSetViewport(command_buffer_, 0, 1, &viewport);
    vkCmdSetScissor(command_buffer_, 0, 1, &scissor);
    vkCmdBindPipeline(command_buffer_, VK_PIPELINE_BIND_POINT_GRAPHICS,
                      present_pipeline_);
    vkCmdBindDescriptorSets(command_buffer_, VK_PIPELINE_BIND_POINT_GRAPHICS,
                            present_pipeline_layout_, 0, 1, &set, 0, nullptr);
    struct {
        std::uint32_t output_hdr;
        std::uint32_t source_hdr;
        float exposure;
    } present_push{};
    present_push.output_hdr = hdr_output_ ? 1u : 0u;
    present_push.source_hdr = source_mode;
    present_push.exposure = 1.0f;
    vkCmdPushConstants(command_buffer_, present_pipeline_layout_,
                       VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(present_push),
                       &present_push);
    vkCmdDraw(command_buffer_, 3, 1, 0, 0);
    vkCmdEndRendering(command_buffer_);

    VkImageMemoryBarrier present_barrier{};
    present_barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    present_barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    present_barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    present_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    present_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    present_barrier.image = swapchain_images_[image_index];
    present_barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    present_barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    vkCmdPipelineBarrier(command_buffer_, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &present_barrier);

    vkEndCommandBuffer(command_buffer_);

    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &acquire_semaphore_;
    submit.pWaitDstStageMask = &wait_stage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command_buffer_;
    VkSemaphore render_semaphore = render_semaphores_[image_index];
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &render_semaphore;
    result = vkQueueSubmit(queue_, 1, &submit, fence_);
    if (result != VK_SUCCESS) {
        error = std::format("vkQueueSubmit(present): {}", result_text(result));
        return false;
    }
    result = vkWaitForFences(device_, 1, &fence_, VK_TRUE,
                             std::numeric_limits<std::uint64_t>::max());
    if (result != VK_SUCCESS) {
        error = std::format("vkWaitForFences(render): {}", result_text(result));
        return false;
    }

    VkPresentInfoKHR present{};
    present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = &render_semaphore;
    present.swapchainCount = 1;
    present.pSwapchains = &swapchain_;
    present.pImageIndices = &image_index;
    result = vkQueuePresentKHR(queue_, &present);
    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        swapchain_dirty_ = true;
    } else if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
        error = std::format("vkQueuePresentKHR: {}", result_text(result));
        return false;
    }

    ++frames_presented_;
    return true;
}

bool VulkanRenderer::upload_vfg(const VfgFrameView& frame, std::string& error) {
    if (vfg_staging_ == VK_NULL_HANDLE || vfg_image_.image == VK_NULL_HANDLE ||
        vfg_staging_mapped_ == nullptr || frame.pixels == nullptr) {
        error = "VFG upload resources are incomplete";
        return false;
    }
    const VkDeviceSize row_bytes = VkDeviceSize(frame.width) * 4;
    if (row_bytes > VkDeviceSize(frame.pitch) ||
        VkDeviceSize(frame.pitch) * frame.height > vfg_staging_size_) {
        error = "VFG frame does not fit staging buffer";
        return false;
    }
    auto* destination = static_cast<std::uint8_t*>(vfg_staging_mapped_);
    const auto* source = static_cast<const std::uint8_t*>(frame.pixels);
    if (frame.pitch == static_cast<int>(row_bytes)) {
        std::memcpy(destination, source, std::size_t(row_bytes) * frame.height);
    } else {
        for (std::uint32_t y = 0; y < frame.height; ++y) {
            std::memcpy(destination + VkDeviceSize(y) * row_bytes,
                        source + VkDeviceSize(y) * frame.pitch, row_bytes);
        }
    }

    VkResult result = vkWaitForFences(device_, 1, &fence_, VK_TRUE,
                                      std::numeric_limits<std::uint64_t>::max());
    if (result != VK_SUCCESS) {
        error = std::format("vkWaitForFences(vfg): {}", result_text(result));
        return false;
    }
    vkResetFences(device_, 1, &fence_);
    vkResetCommandBuffer(command_buffer_, 0);
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(command_buffer_, &begin);

    VkImageMemoryBarrier before{};
    before.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    before.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    before.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    before.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    before.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    before.image = vfg_image_.image;
    before.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    before.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT;
    before.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(command_buffer_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &before);

    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {frame.width, frame.height, 1};
    vkCmdCopyBufferToImage(command_buffer_, vfg_staging_, vfg_image_.image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);

    VkImageMemoryBarrier after = before;
    after.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    after.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    after.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    after.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
    vkCmdPipelineBarrier(command_buffer_, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &after);
    vkEndCommandBuffer(command_buffer_);

    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command_buffer_;
    result = vkQueueSubmit(queue_, 1, &submit, fence_);
    if (result != VK_SUCCESS) {
        error = std::format("vkQueueSubmit(vfg upload): {}", result_text(result));
        return false;
    }
    result = vkWaitForFences(device_, 1, &fence_, VK_TRUE,
                             std::numeric_limits<std::uint64_t>::max());
    if (result != VK_SUCCESS) {
        error = std::format("vkWaitForFences(vfg upload): {}",
                            result_text(result));
        return false;
    }
    return true;
}

bool VulkanRenderer::render_vfg(const VideoFrame& frame, std::string& error) {
    if (!vfg_available_ || vfg_image_.view == VK_NULL_HANDLE) {
        error = "VFG is not ready";
        return false;
    }
    if (frame.hdr != vfg_hdr_) {
        error = "VFG source/display bit-depth mismatch";
        return false;
    }
    if (frame.timestamp > 0.0 && last_source_timestamp_ > 0.0) {
        const double delta = frame.timestamp - last_source_timestamp_;
        if (delta > 0.002 && delta < 0.25) {
            source_interval_s_ = source_interval_s_ > 0.0
                                     ? source_interval_s_ * 0.75 + delta * 0.25
                                     : delta;
        }
    }

    const int multiplier = mfg_mode_ + 1;
    VfgFrameView source;
    bool has_previous = false;
    if (!vfg_.begin(frame, multiplier, source, has_previous, error)) {
        return false;
    }

    const auto start = std::chrono::steady_clock::now();
    const double interval =
        std::max(0.001, (source_interval_s_ > 0.0 ? source_interval_s_ : 1.0 / 60.0) /
                            double(multiplier));
    if (has_previous) {
        for (int i = 1; i < multiplier; ++i) {
            VfgFrameView generated;
            if (!vfg_.generate(i, multiplier, generated, error)) return false;
            if (i > 1) {
                std::this_thread::sleep_until(
                    start + std::chrono::duration<double>((i - 1) * interval));
            }
            if (!upload_vfg(generated, error)) return false;
            if (!present_image(vfg_image_.view, 2, error)) return false;
        }
        std::this_thread::sleep_until(
            start + std::chrono::duration<double>((multiplier - 1) * interval));
    }
    if (!upload_vfg(source, error)) return false;
    if (!present_image(vfg_image_.view, 2, error)) return false;

    vfg_.commit();
    last_source_timestamp_ = frame.timestamp;
    has_previous_ = true;
    return true;
}

bool VulkanRenderer::render(const VideoFrame& frame, std::string& error) {
    if (device_ == VK_NULL_HANDLE || swapchain_ == VK_NULL_HANDLE) {
        error = "swapchain is not initialized";
        return false;
    }
    if (frame.width == 0 || frame.height == 0 || frame.stride == 0 ||
        frame.bytes.empty()) {
        error = "empty video frame";
        return false;
    }
    if (frame.bytes.size() > input_capacity_) {
        error = std::format("frame {} bytes exceeds input buffer {}", frame.bytes.size(),
                            input_capacity_);
        return false;
    }
    if (!ensure_images(frame.width, frame.height, error)) return false;
    if (mfg_mode_ > 0 && vfg_available_ && frame.hdr == vfg_hdr_) {
        return render_vfg(frame, error);
    }

    VkResult result = vkWaitForFences(device_, 1, &fence_, VK_TRUE,
                                      std::numeric_limits<std::uint64_t>::max());
    if (result != VK_SUCCESS) {
        error = std::format("vkWaitForFences: {}", result_text(result));
        return false;
    }
    vkResetFences(device_, 1, &fence_);

    std::memcpy(input_mapped_, frame.bytes.data(), frame.bytes.size());

    const std::uint32_t previous_index = next_color_index_;
    color_index_ = next_color_index_;
    next_color_index_ ^= 1u;

    // V4L2 timestamps are the source cadence after capture decimation. MFG
    // must spread generated frames over that interval; presenting them
    // back-to-back makes the compositor discard all but the last one.
    if (frame.timestamp > 0.0 && last_source_timestamp_ > 0.0) {
        const double delta = frame.timestamp - last_source_timestamp_;
        if (delta > 0.002 && delta < 0.25) {
            source_interval_s_ =
                source_interval_s_ > 0.0
                    ? source_interval_s_ * 0.75 + delta * 0.25
                    : delta;
        }
    }

    const bool mfg_enabled = mfg_available_ && mfg_mode_ > 0;
    const bool mfg_active = mfg_enabled && has_previous_;
    const bool flow_active =
        mfg_active && frame_generator_.flow_available();
    const std::uint32_t multiplier =
        mfg_active ? static_cast<std::uint32_t>(mfg_mode_ + 1) : 1u;

    result = vkResetCommandBuffer(command_buffer_, 0);
    if (result != VK_SUCCESS) {
        error = std::format("vkResetCommandBuffer: {}", result_text(result));
        return false;
    }
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(command_buffer_, &begin);

    VkBufferMemoryBarrier buffer_barrier{};
    buffer_barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    buffer_barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
    buffer_barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    buffer_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    buffer_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    buffer_barrier.buffer = input_buffer_;
    buffer_barrier.offset = 0;
    buffer_barrier.size = frame.bytes.size();
    vkCmdPipelineBarrier(command_buffer_, VK_PIPELINE_STAGE_HOST_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 1,
                         &buffer_barrier, 0, nullptr);

    VkImageMemoryBarrier color_before{};
    color_before.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    color_before.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    color_before.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    color_before.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    color_before.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    color_before.image = color_images_[color_index_].image;
    color_before.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    color_before.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT |
                                 VK_ACCESS_MEMORY_WRITE_BIT;
    color_before.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(command_buffer_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &color_before);

    vkCmdBindPipeline(command_buffer_, VK_PIPELINE_BIND_POINT_COMPUTE,
                      compute_pipeline_);
    vkCmdBindDescriptorSets(command_buffer_, VK_PIPELINE_BIND_POINT_COMPUTE,
                            compute_pipeline_layout_, 0, 1,
                            &compute_sets_[color_index_], 0, nullptr);
    struct {
        std::uint32_t width;
        std::uint32_t height;
        std::uint32_t stride;
        std::uint32_t mode;
        std::uint32_t range;
    } push{};
    push.width = frame.width;
    push.height = frame.height;
    push.stride = frame.stride;
    if (frame.fourcc == 0x33524742u) {  // 'BGR3'
        push.mode = frame.hdr ? 2u : 1u;
    } else if (frame.fourcc == 0x30313050u) {  // P010
        push.mode = frame.hdr ? 3u : 4u;
    } else {
        push.mode = 0u;
    }
    push.range = frame.limited ? 1u : 0u;
    vkCmdPushConstants(command_buffer_, compute_pipeline_layout_,
                       VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    const std::uint32_t groups_x = (frame.width + 7) / 8;
    const std::uint32_t groups_y = (frame.height + 7) / 8;
    vkCmdDispatch(command_buffer_, groups_x, groups_y, 1);

    if (mfg_enabled) {
        frame_generator_.prepare(command_buffer_, mfg_images_, color_index_,
                                 frame.hdr);
    }

    VkImageMemoryBarrier color_ready{};
    color_ready.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    color_ready.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    color_ready.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    color_ready.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    color_ready.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    color_ready.image = color_images_[color_index_].image;
    color_ready.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    color_ready.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    color_ready.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
    vkCmdPipelineBarrier(command_buffer_, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &color_ready);

    vkEndCommandBuffer(command_buffer_);

    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command_buffer_;
    if (flow_active) {
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &flow_ready_semaphore_;
    }
    result = vkQueueSubmit(queue_, 1, &submit, fence_);
    if (result != VK_SUCCESS) {
        error = std::format("vkQueueSubmit(prep): {}", result_text(result));
        return false;
    }
    result = vkWaitForFences(device_, 1, &fence_, VK_TRUE,
                             std::numeric_limits<std::uint64_t>::max());
    if (result != VK_SUCCESS) {
        error = std::format("vkWaitForFences(prep): {}", result_text(result));
        return false;
    }

    bool mfg_generated = false;
    if (mfg_active) {
        bool flow_ran = false;
        if (flow_active) {
            vkResetFences(device_, 1, &optical_fence_);
            vkResetCommandBuffer(optical_command_buffer_, 0);
            VkCommandBufferBeginInfo optical_begin{};
            optical_begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            optical_begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vkBeginCommandBuffer(optical_command_buffer_, &optical_begin);
            flow_ran = frame_generator_.run_flow(
                optical_command_buffer_, mfg_images_, color_index_,
                previous_index, error);
            vkEndCommandBuffer(optical_command_buffer_);

            VkPipelineStageFlags flow_wait = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
            VkSubmitInfo flow_submit{};
            flow_submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            flow_submit.waitSemaphoreCount = 1;
            flow_submit.pWaitSemaphores = &flow_ready_semaphore_;
            flow_submit.pWaitDstStageMask = &flow_wait;
            flow_submit.commandBufferCount = 1;
            flow_submit.pCommandBuffers = &optical_command_buffer_;
            flow_submit.signalSemaphoreCount = 1;
            flow_submit.pSignalSemaphores = &flow_done_semaphore_;
            result = vkQueueSubmit(optical_queue_, 1, &flow_submit,
                                   optical_fence_);
            if (result != VK_SUCCESS) {
                error = std::format("vkQueueSubmit(optical): {}",
                                    result_text(result));
                return false;
            }
            result = vkWaitForFences(device_, 1, &optical_fence_, VK_TRUE,
                                     std::numeric_limits<std::uint64_t>::max());
            if (result != VK_SUCCESS) {
                error = std::format("vkWaitForFences(optical): {}",
                                    result_text(result));
                return false;
            }
        }

        result = vkResetCommandBuffer(command_buffer_, 0);
        if (result != VK_SUCCESS) {
            error = std::format("vkResetCommandBuffer(eval): {}",
                                result_text(result));
            return false;
        }
        vkBeginCommandBuffer(command_buffer_, &begin);
        frame_generator_.finish_flow(command_buffer_, mfg_images_, flow_ran);
        if (!frame_generator_.evaluate(command_buffer_, mfg_images_,
                                       color_index_, frame.hdr, multiplier,
                                       error)) {
            log::warn("mfg: {}", error);
            mfg_available_ = false;
            mfg_mode_ = 0;
            mfg_max_mode_ = 0;
        } else {
            mfg_generated = true;
        }
        vkEndCommandBuffer(command_buffer_);

        VkPipelineStageFlags eval_wait = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        VkSubmitInfo eval_submit{};
        eval_submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        if (flow_active) {
            eval_submit.waitSemaphoreCount = 1;
            eval_submit.pWaitSemaphores = &flow_done_semaphore_;
            eval_submit.pWaitDstStageMask = &eval_wait;
        }
        eval_submit.commandBufferCount = 1;
        eval_submit.pCommandBuffers = &command_buffer_;
        vkResetFences(device_, 1, &fence_);
        result = vkQueueSubmit(queue_, 1, &eval_submit, fence_);
        if (result != VK_SUCCESS) {
            error = std::format("vkQueueSubmit(eval): {}", result_text(result));
            return false;
        }
        result = vkWaitForFences(device_, 1, &fence_, VK_TRUE,
                                 std::numeric_limits<std::uint64_t>::max());
        if (result != VK_SUCCESS) {
            error = std::format("vkWaitForFences(eval): {}", result_text(result));
            return false;
        }
    }

    if (mfg_generated) {
        const std::uint32_t generated =
            static_cast<std::uint32_t>(mfg_mode_);
        const double source_interval =
            source_interval_s_ > 0.0 ? source_interval_s_ : 1.0 / 60.0;
        const double output_interval =
            std::max(0.001, source_interval / double(multiplier));
        const auto start = std::chrono::steady_clock::now();
        for (std::uint32_t i = 0; i < generated; ++i) {
            if (i != 0) {
                std::this_thread::sleep_until(
                    start + std::chrono::duration<double>(i * output_interval));
            }
            if (!present_image(generated_images_[i].view, frame.hdr ? 1u : 0u, error)) {
                return false;
            }
        }
        // Delay the real source frame until the generated frames have had
        // their share of the source interval. The next source frame then
        // arrives one output interval later.
        std::this_thread::sleep_until(
            start + std::chrono::duration<double>(generated * output_interval));
    }
    if (!present_image(color_images_[color_index_].view, frame.hdr ? 1u : 0u, error)) {
        return false;
    }
    last_source_timestamp_ = frame.timestamp;
    has_previous_ = true;
    return true;
}

void VulkanRenderer::shutdown() {
    if (device_ != VK_NULL_HANDLE) vkDeviceWaitIdle(device_);
    frame_generator_.shutdown();
    destroy_images();
    destroy_swapchain();
    if (present_pipeline_layout_ != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(device_, present_pipeline_layout_, nullptr);
        present_pipeline_layout_ = VK_NULL_HANDLE;
    }
    if (compute_pipeline_ != VK_NULL_HANDLE) {
        vkDestroyPipeline(device_, compute_pipeline_, nullptr);
        compute_pipeline_ = VK_NULL_HANDLE;
    }
    if (compute_pipeline_layout_ != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(device_, compute_pipeline_layout_, nullptr);
        compute_pipeline_layout_ = VK_NULL_HANDLE;
    }
    if (descriptor_pool_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(device_, descriptor_pool_, nullptr);
        descriptor_pool_ = VK_NULL_HANDLE;
    }
    if (present_layout_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(device_, present_layout_, nullptr);
        present_layout_ = VK_NULL_HANDLE;
    }
    if (compute_layout_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(device_, compute_layout_, nullptr);
        compute_layout_ = VK_NULL_HANDLE;
    }
    if (sampler_ != VK_NULL_HANDLE) {
        vkDestroySampler(device_, sampler_, nullptr);
        sampler_ = VK_NULL_HANDLE;
    }
    if (input_mapped_ != nullptr) {
        vkUnmapMemory(device_, input_memory_);
        input_mapped_ = nullptr;
    }
    if (input_buffer_ != VK_NULL_HANDLE) {
        vkDestroyBuffer(device_, input_buffer_, nullptr);
        input_buffer_ = VK_NULL_HANDLE;
    }
    if (input_memory_ != VK_NULL_HANDLE) {
        vkFreeMemory(device_, input_memory_, nullptr);
        input_memory_ = VK_NULL_HANDLE;
    }
    const auto destroy_semaphore = [&](VkSemaphore& semaphore) {
        if (semaphore != VK_NULL_HANDLE) {
            vkDestroySemaphore(device_, semaphore, nullptr);
            semaphore = VK_NULL_HANDLE;
        }
    };
    destroy_semaphore(acquire_semaphore_);
    destroy_semaphore(flow_ready_semaphore_);
    destroy_semaphore(flow_done_semaphore_);
    if (optical_fence_ != VK_NULL_HANDLE) {
        vkDestroyFence(device_, optical_fence_, nullptr);
        optical_fence_ = VK_NULL_HANDLE;
    }
    if (fence_ != VK_NULL_HANDLE) {
        vkDestroyFence(device_, fence_, nullptr);
        fence_ = VK_NULL_HANDLE;
    }
    if (optical_pool_ != VK_NULL_HANDLE) {
        vkDestroyCommandPool(device_, optical_pool_, nullptr);
        optical_pool_ = VK_NULL_HANDLE;
    }
    if (command_pool_ != VK_NULL_HANDLE) {
        vkDestroyCommandPool(device_, command_pool_, nullptr);
        command_pool_ = VK_NULL_HANDLE;
    }
    if (device_ != VK_NULL_HANDLE) {
        vkDestroyDevice(device_, nullptr);
        device_ = VK_NULL_HANDLE;
    }
    if (surface_ != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(instance_, surface_, nullptr);
        surface_ = VK_NULL_HANDLE;
    }
    if (instance_ != VK_NULL_HANDLE) {
        vkDestroyInstance(instance_, nullptr);
        instance_ = VK_NULL_HANDLE;
    }
}

}  // namespace nrviewer
