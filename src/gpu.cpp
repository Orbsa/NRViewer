#include "gpu.h"

#include <format>
#include <iostream>
#include <set>
#include <string>
#include <vector>

#include <vulkan/vulkan.h>

#include "log.h"

namespace nrviewer {

namespace {

std::set<std::string> enumerate_instance_extensions() {
    std::uint32_t count = 0;
    std::set<std::string> result;
    if (vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr) != VK_SUCCESS) {
        return result;
    }
    std::vector<VkExtensionProperties> extensions(count);
    if (vkEnumerateInstanceExtensionProperties(nullptr, &count, extensions.data()) !=
        VK_SUCCESS) {
        return result;
    }
    for (const VkExtensionProperties& extension : extensions) {
        result.emplace(extension.extensionName);
    }
    return result;
}

std::set<std::string> enumerate_device_extensions(VkPhysicalDevice device) {
    std::uint32_t count = 0;
    std::set<std::string> result;
    if (vkEnumerateDeviceExtensionProperties(device, nullptr, &count, nullptr) !=
        VK_SUCCESS) {
        return result;
    }
    std::vector<VkExtensionProperties> extensions(count);
    if (vkEnumerateDeviceExtensionProperties(device, nullptr, &count, extensions.data()) !=
        VK_SUCCESS) {
        return result;
    }
    for (const VkExtensionProperties& extension : extensions) {
        result.emplace(extension.extensionName);
    }
    return result;
}

bool has(const std::set<std::string>& extensions, const char* name) {
    return extensions.contains(name);
}

const char* device_type_name(VkPhysicalDeviceType type) {
    switch (type) {
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return "integrated";
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return "discrete";
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return "virtual";
        case VK_PHYSICAL_DEVICE_TYPE_CPU: return "cpu";
        default: return "other";
    }
}

std::string version_string(std::uint32_t version) {
    return std::format("{}.{}.{}", VK_API_VERSION_MAJOR(version),
                       VK_API_VERSION_MINOR(version), VK_API_VERSION_PATCH(version));
}

}  // namespace

bool probe_vulkan() {
    std::uint32_t loader_version = VK_API_VERSION_1_0;
    if (vkEnumerateInstanceVersion(&loader_version) != VK_SUCCESS) {
        loader_version = VK_API_VERSION_1_0;
    }

    VkApplicationInfo application{};
    application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    application.pApplicationName = "NRViewer";
    application.applicationVersion = VK_MAKE_API_VERSION(0, 0, 1, 0);
    application.pEngineName = "NRViewer";
    application.engineVersion = VK_MAKE_API_VERSION(0, 0, 1, 0);
    application.apiVersion = VK_API_VERSION_1_3;

    VkInstanceCreateInfo create_info{};
    create_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    create_info.pApplicationInfo = &application;

    VkInstance instance = VK_NULL_HANDLE;
    const VkResult created = vkCreateInstance(&create_info, nullptr, &instance);
    if (created != VK_SUCCESS) {
        log::error("vkCreateInstance failed: {}", static_cast<int>(created));
        return false;
    }

    const std::set<std::string> instance_extensions = enumerate_instance_extensions();
    std::cout << std::format("vulkan: loader {}\n", version_string(loader_version))
              << std::format(
                     "  instance: wayland={} surface={} swapchain_colorspace={} "
                     "external_memory={} external_fence={}\n",
                     has(instance_extensions, "VK_KHR_wayland_surface"),
                     has(instance_extensions, VK_KHR_SURFACE_EXTENSION_NAME),
                     has(instance_extensions, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME),
                     has(instance_extensions, VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME),
                     has(instance_extensions, VK_KHR_EXTERNAL_FENCE_CAPABILITIES_EXTENSION_NAME));

    std::uint32_t device_count = 0;
    VkResult result = vkEnumeratePhysicalDevices(instance, &device_count, nullptr);
    if (result != VK_SUCCESS || device_count == 0) {
        log::error("no Vulkan physical devices (result {})", static_cast<int>(result));
        vkDestroyInstance(instance, nullptr);
        return false;
    }
    std::vector<VkPhysicalDevice> devices(device_count);
    result = vkEnumeratePhysicalDevices(instance, &device_count, devices.data());
    if (result != VK_SUCCESS) {
        log::error("vkEnumeratePhysicalDevices failed: {}", static_cast<int>(result));
        vkDestroyInstance(instance, nullptr);
        return false;
    }

    bool found_nvidia = false;
    for (std::uint32_t index = 0; index < device_count; ++index) {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(devices[index], &properties);
        const std::set<std::string> device_extensions =
            enumerate_device_extensions(devices[index]);
        if (properties.vendorID == 0x10de) found_nvidia = true;

        std::cout << std::format(
            "gpu {}: {} [{}] vendor=0x{:04x} device=0x{:04x} api={} driver=0x{:08x}\n",
            index, std::string_view(properties.deviceName),
            device_type_name(properties.deviceType),
            properties.vendorID, properties.deviceID, version_string(properties.apiVersion),
            properties.driverVersion)
                  << std::format(
                         "  nl: optical_flow={} dma_buf={} external_memory_fd={} "
                         "external_semaphore_fd={}\n",
                         has(device_extensions, VK_NV_OPTICAL_FLOW_EXTENSION_NAME),
                         has(device_extensions, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME),
                         has(device_extensions, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME),
                         has(device_extensions, VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME))
                  << std::format(
                         "  present: present_id={} present_wait={} hdr_metadata={} "
                         "swapchain={}\n",
                         has(device_extensions, VK_KHR_PRESENT_ID_EXTENSION_NAME),
                         has(device_extensions, VK_KHR_PRESENT_WAIT_EXTENSION_NAME),
                         has(device_extensions, VK_EXT_HDR_METADATA_EXTENSION_NAME),
                         has(device_extensions, VK_KHR_SWAPCHAIN_EXTENSION_NAME));
    }

    if (!found_nvidia) {
        log::warn("no NVIDIA physical device found; DLSS-G/NR will be unavailable");
    }

    vkDestroyInstance(instance, nullptr);
    return true;
}

}  // namespace nrviewer
