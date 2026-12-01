#pragma once

namespace nrviewer {

// Enumerates the Vulkan loader and physical devices, and reports the
// extensions the renderer and NGX path depend on. Creates no VkDevice.
bool probe_vulkan();

}  // namespace nrviewer
