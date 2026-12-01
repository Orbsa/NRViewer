#include "output/frame_generator.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <format>
#include <limits>
#include <vector>

#include "log.h"
#include "shader_spv.h"

#if defined(NRVIEWER_HAVE_NGX)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#include <nvsdk_ngx_helpers.h>
#include <nvsdk_ngx_helpers_dlssg_vk.h>
#include <nvsdk_ngx_helpers_vk.h>
#pragma GCC diagnostic pop
#endif

namespace nrviewer {

namespace {

constexpr char kProjectId[] = "7d4c2f0e-5b1a-4c38-9e61-2f8a6b3d9c10";

VkOpticalFlowGridSizeFlagsNV grid_bit(std::uint32_t factor) {
    switch (factor) {
        case 8: return VK_OPTICAL_FLOW_GRID_SIZE_8X8_BIT_NV;
        case 4: return VK_OPTICAL_FLOW_GRID_SIZE_4X4_BIT_NV;
        case 2: return VK_OPTICAL_FLOW_GRID_SIZE_2X2_BIT_NV;
        default: return VK_OPTICAL_FLOW_GRID_SIZE_1X1_BIT_NV;
    }
}

VkShaderModule make_module(VkDevice device, const unsigned char* data,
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

bool create_compute(VkDevice device, VkPipelineLayout layout,
                    const unsigned char* data, unsigned int length,
                    VkPipeline& pipeline) {
    VkShaderModule module = make_module(device, data, length);
    if (module == VK_NULL_HANDLE) return false;
    VkComputePipelineCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.module = module;
    info.stage.pName = "main";
    info.layout = layout;
    const VkResult result =
        vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline);
    vkDestroyShaderModule(device, module, nullptr);
    return result == VK_SUCCESS;
}

}  // namespace

FrameGenerator::FrameGenerator() = default;

FrameGenerator::~FrameGenerator() { shutdown(); }

bool FrameGenerator::initialize(VkInstance instance, VkPhysicalDevice physical,
                                VkDevice device, VkQueue graphics_queue,
                                std::uint32_t graphics_family,
                                VkQueue optical_queue,
                                std::uint32_t optical_family,
                                const char* runtime_dir, std::string& error) {
    instance_ = instance;
    physical_ = physical;
    device_ = device;
    graphics_queue_ = graphics_queue;
    graphics_family_ = graphics_family;
    optical_queue_ = optical_queue;
    optical_family_ = optical_family;

    query_flow_formats_ =
        reinterpret_cast<PFN_vkGetPhysicalDeviceOpticalFlowImageFormatsNV>(
            vkGetInstanceProcAddr(instance_, "vkGetPhysicalDeviceOpticalFlowImageFormatsNV"));
    create_flow_session_ =
        reinterpret_cast<PFN_vkCreateOpticalFlowSessionNV>(
            vkGetDeviceProcAddr(device_, "vkCreateOpticalFlowSessionNV"));
    destroy_flow_session_ =
        reinterpret_cast<PFN_vkDestroyOpticalFlowSessionNV>(
            vkGetDeviceProcAddr(device_, "vkDestroyOpticalFlowSessionNV"));
    bind_flow_image_ =
        reinterpret_cast<PFN_vkBindOpticalFlowSessionImageNV>(
            vkGetDeviceProcAddr(device_, "vkBindOpticalFlowSessionImageNV"));
    cmd_flow_execute_ =
        reinterpret_cast<PFN_vkCmdOpticalFlowExecuteNV>(
            vkGetDeviceProcAddr(device_, "vkCmdOpticalFlowExecuteNV"));

#if !defined(NRVIEWER_HAVE_NGX)
    (void)runtime_dir;
    error = "built without the NVIDIA DLSS SDK";
    return false;
#else
    if (runtime_dir == nullptr || *runtime_dir == '\0') {
        error = "DLSS runtime directory is not configured";
        return false;
    }
    std::filesystem::path runtime_path(runtime_dir);
    std::filesystem::path data_path =
        std::filesystem::temp_directory_path() / "nrviewer-ngx";
    std::error_code ec;
    std::filesystem::create_directories(data_path, ec);
    std::wstring runtime = runtime_path.wstring();
    if (!runtime.empty() && runtime.back() != L'/') runtime.push_back(L'/');
    const wchar_t* paths[1] = {runtime.c_str()};
    NVSDK_NGX_FeatureCommonInfo feature_info{};
    feature_info.PathListInfo.Path = paths;
    feature_info.PathListInfo.Length = 1;
    NVSDK_NGX_Result result = NVSDK_NGX_VULKAN_Init_with_ProjectID(
        kProjectId, NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0",
        data_path.wstring().c_str(), instance_, physical_, device_,
        vkGetInstanceProcAddr, vkGetDeviceProcAddr, &feature_info,
        NVSDK_NGX_Version_API);
    if (NVSDK_NGX_FAILED(result)) {
        error = std::format("NVSDK_NGX_VULKAN_Init_with_ProjectID: {}",
                            static_cast<int>(result));
        return false;
    }
    ngx_initialized_ = true;

    NVSDK_NGX_Parameter* caps = nullptr;
    result = NVSDK_NGX_VULKAN_GetCapabilityParameters(&caps);
    if (NVSDK_NGX_FAILED(result) || caps == nullptr) {
        error = std::format("NVSDK_NGX_VULKAN_GetCapabilityParameters: {}",
                            static_cast<int>(result));
        return false;
    }
    ngx_caps_ = caps;

    unsigned int frame_generation = 0;
    unsigned int multi_max = 1;
    NVSDK_NGX_Parameter_GetUI(caps, NVSDK_NGX_Parameter_FrameGeneration_Available,
                              &frame_generation);
    NVSDK_NGX_Parameter_GetUI(caps, NVSDK_NGX_DLSSG_Parameter_MultiFrameCountMax,
                              &multi_max);
    log::info("ngx: dlss-g available={} maxMultiFrame={}", frame_generation,
              multi_max);
    if (frame_generation == 0 || multi_max < 2) {
        error = "DLSS-G frame generation is not available on this system";
        return false;
    }
    max_multiplier_ = std::min<std::uint32_t>(multi_max, 3);
    available_ = true;

    NVSDK_NGX_Parameter* params = nullptr;
    result = NVSDK_NGX_VULKAN_AllocateParameters(&params);
    if (NVSDK_NGX_FAILED(result) || params == nullptr) {
        error = std::format("NVSDK_NGX_VULKAN_AllocateParameters: {}",
                            static_cast<int>(result));
        available_ = false;
        return false;
    }
    ngx_params_ = params;
    return true;
#endif
}

bool FrameGenerator::select_flow(std::uint32_t width, std::uint32_t height) {
    flow_available_ = false;
    flow_input_format_ = VK_FORMAT_UNDEFINED;
    flow_format_ = VK_FORMAT_UNDEFINED;
    flow_grid_ = 1;
    flow_width_ = width;
    flow_height_ = height;

    if (device_ == VK_NULL_HANDLE || optical_family_ == UINT32_MAX ||
        query_flow_formats_ == nullptr || create_flow_session_ == nullptr ||
        bind_flow_image_ == nullptr || cmd_flow_execute_ == nullptr) {
        return false;
    }

    VkPhysicalDeviceOpticalFlowPropertiesNV props{};
    props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPTICAL_FLOW_PROPERTIES_NV;
    VkPhysicalDeviceProperties2 props2{};
    props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    props2.pNext = &props;
    vkGetPhysicalDeviceProperties2(physical_, &props2);
    if (width < props.minWidth || height < props.minHeight ||
        width > props.maxWidth || height > props.maxHeight) {
        log::warn("nvof: {}x{} outside limits {}x{}..{}x{}", width, height,
                  props.minWidth, props.minHeight, props.maxWidth,
                  props.maxHeight);
        return false;
    }

    const VkOpticalFlowGridSizeFlagsNV supported = props.supportedOutputGridSizes;
    std::uint32_t grid = 1;
    for (std::uint32_t candidate : {8u, 4u, 2u}) {
        if ((supported & grid_bit(candidate)) && width % candidate == 0 &&
            height % candidate == 0) {
            grid = candidate;
            break;
        }
    }
    if ((supported & grid_bit(1)) == 0) {
        log::warn("nvof: no supported output grid size");
        return false;
    }

    auto query = [&](VkOpticalFlowUsageFlagsNV usage,
                     const std::vector<VkFormat>& preferred, VkFormat& out) {
        VkOpticalFlowImageFormatInfoNV info{};
        info.sType = VK_STRUCTURE_TYPE_OPTICAL_FLOW_IMAGE_FORMAT_INFO_NV;
        info.usage = usage;
        std::uint32_t count = 0;
        if (query_flow_formats_(physical_, &info, &count, nullptr) != VK_SUCCESS ||
            count == 0) {
            return false;
        }
        std::vector<VkOpticalFlowImageFormatPropertiesNV> formats(count);
        for (auto& format : formats) {
            format.sType =
                VK_STRUCTURE_TYPE_OPTICAL_FLOW_IMAGE_FORMAT_PROPERTIES_NV;
        }
        if (query_flow_formats_(physical_, &info, &count, formats.data()) !=
            VK_SUCCESS) {
            return false;
        }
        for (VkFormat candidate : preferred) {
            for (const auto& format : formats) {
                if (format.format == candidate) {
                    out = candidate;
                    return true;
                }
            }
        }
        return false;
    };

    VkFormat input = VK_FORMAT_UNDEFINED;
    VkFormat flow = VK_FORMAT_UNDEFINED;
    if (!query(VK_OPTICAL_FLOW_USAGE_INPUT_BIT_NV,
               {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM}, input) ||
        !query(VK_OPTICAL_FLOW_USAGE_OUTPUT_BIT_NV,
               {VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16_SFIXED5_NV}, flow)) {
        log::warn("nvof: required image formats are not supported");
        return false;
    }
    if (input != VK_FORMAT_R8G8B8A8_UNORM &&
        input != VK_FORMAT_B8G8R8A8_UNORM) {
        log::warn("nvof: 8-bit RGBA/BGRA input is not supported (got {})",
                  static_cast<int>(input));
        return false;
    }
    if (flow != VK_FORMAT_R16G16_SFLOAT && flow != VK_FORMAT_R16G16_SFIXED5_NV) {
        log::warn("nvof: unsupported flow format {}", static_cast<int>(flow));
        return false;
    }
    flow_input_format_ = input;
    flow_format_ = flow;
    flow_grid_ = grid;
    flow_width_ = width / grid;
    flow_height_ = height / grid;
    flow_available_ = true;
    log::info("nvof: {}x{} grid={} input={} flow={}", width, height, grid,
              static_cast<int>(input), static_cast<int>(flow));
    return true;
}

bool FrameGenerator::create_flow_pipelines(std::string& error) {
    if (flow_input_pipeline_ != VK_NULL_HANDLE &&
        flow_convert_fixed5_pipeline_ != VK_NULL_HANDLE &&
        flow_convert_float_pipeline_ != VK_NULL_HANDLE) {
        return true;
    }
    VkDescriptorSetLayoutBinding bindings[2]{};
    for (std::uint32_t i = 0; i < 2; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo layout_info{};
    layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layout_info.bindingCount = 2;
    layout_info.pBindings = bindings;
    VkResult result = vkCreateDescriptorSetLayout(device_, &layout_info, nullptr,
                                                  &flow_input_layout_);
    if (result != VK_SUCCESS) {
        error = "failed to create flow input descriptor layout";
        return false;
    }
    result = vkCreateDescriptorSetLayout(device_, &layout_info, nullptr,
                                         &flow_convert_layout_);
    if (result != VK_SUCCESS) {
        error = "failed to create flow convert descriptor layout";
        return false;
    }

    VkPushConstantRange input_range{};
    input_range.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    input_range.size = sizeof(std::uint32_t) * 3;
    VkPipelineLayoutCreateInfo input_pipeline_info{};
    input_pipeline_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    input_pipeline_info.setLayoutCount = 1;
    input_pipeline_info.pSetLayouts = &flow_input_layout_;
    input_pipeline_info.pushConstantRangeCount = 1;
    input_pipeline_info.pPushConstantRanges = &input_range;
    result = vkCreatePipelineLayout(device_, &input_pipeline_info, nullptr,
                                    &flow_input_pipeline_layout_);
    if (result != VK_SUCCESS) {
        error = "failed to create flow input pipeline layout";
        return false;
    }

    VkPushConstantRange convert_range{};
    convert_range.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    convert_range.size = sizeof(std::uint32_t) * 5 + sizeof(float);
    VkPipelineLayoutCreateInfo convert_pipeline_info{};
    convert_pipeline_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    convert_pipeline_info.setLayoutCount = 1;
    convert_pipeline_info.pSetLayouts = &flow_convert_layout_;
    convert_pipeline_info.pushConstantRangeCount = 1;
    convert_pipeline_info.pPushConstantRanges = &convert_range;
    result = vkCreatePipelineLayout(device_, &convert_pipeline_info, nullptr,
                                    &flow_convert_pipeline_layout_);
    if (result != VK_SUCCESS) {
        error = "failed to create flow convert pipeline layout";
        return false;
    }

    if (!create_compute(device_, flow_input_pipeline_layout_, flow_input_comp,
                        flow_input_comp_len, flow_input_pipeline_) ||
        !create_compute(device_, flow_convert_pipeline_layout_,
                        flow_convert_fixed5, flow_convert_fixed5_len,
                        flow_convert_fixed5_pipeline_) ||
        !create_compute(device_, flow_convert_pipeline_layout_,
                        flow_convert_float, flow_convert_float_len,
                        flow_convert_float_pipeline_)) {
        error = "failed to create flow compute pipelines";
        return false;
    }

    VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 6};
    VkDescriptorPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool_info.maxSets = 3;
    pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = &size;
    result = vkCreateDescriptorPool(device_, &pool_info, nullptr, &flow_pool_);
    if (result != VK_SUCCESS) {
        error = "failed to create flow descriptor pool";
        return false;
    }
    VkDescriptorSetAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    alloc.descriptorPool = flow_pool_;
    alloc.descriptorSetCount = 2;
    alloc.pSetLayouts = &flow_input_layout_;
    result = vkAllocateDescriptorSets(device_, &alloc, flow_input_set_);
    if (result != VK_SUCCESS) {
        error = "failed to allocate flow input descriptor sets";
        return false;
    }
    alloc.descriptorSetCount = 1;
    alloc.pSetLayouts = &flow_convert_layout_;
    result = vkAllocateDescriptorSets(device_, &alloc, &flow_convert_set_);
    if (result != VK_SUCCESS) {
        error = "failed to allocate flow convert descriptor set";
        return false;
    }
    return true;
}

bool FrameGenerator::configure(const MfgImages& images, VkCommandBuffer cmd,
                               std::string& error) {
    destroy_flow();
    reset_pending_ = true;
    available_ = false;

#if !defined(NRVIEWER_HAVE_NGX)
    (void)images;
    (void)cmd;
    error = "built without the NVIDIA DLSS SDK";
    return false;
#else
    if (!ngx_initialized_ || ngx_params_ == nullptr) {
        error = "NGX is not initialized";
        return false;
    }
    if (ngx_feature_ != nullptr) {
        NVSDK_NGX_VULKAN_ReleaseFeature(
            reinterpret_cast<NVSDK_NGX_Handle*>(ngx_feature_));
        ngx_feature_ = nullptr;
    }
    if (!create_flow_pipelines(error)) return false;

    if (flow_available_) {
        VkOpticalFlowSessionCreateInfoNV info{};
        info.sType = VK_STRUCTURE_TYPE_OPTICAL_FLOW_SESSION_CREATE_INFO_NV;
        info.width = images.width;
        info.height = images.height;
        info.imageFormat = flow_input_format_;
        info.flowVectorFormat = flow_format_;
        info.costFormat = VK_FORMAT_UNDEFINED;
        info.outputGridSize = grid_bit(flow_grid_);
        info.hintGridSize = VK_OPTICAL_FLOW_GRID_SIZE_UNKNOWN_NV;
        info.performanceLevel = VK_OPTICAL_FLOW_PERFORMANCE_LEVEL_MEDIUM_NV;
        info.flags = 0;
        if (create_flow_session_(device_, &info, nullptr, &flow_session_) !=
            VK_SUCCESS) {
            log::warn("nvof: session creation failed; using zero motion vectors");
            flow_available_ = false;
        } else {
            VkDescriptorImageInfo input[2]{};
            for (std::uint32_t i = 0; i < 2; ++i) {
                input[i].imageView = images.flow_input_view[i];
                input[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
                VkDescriptorImageInfo color{};
                color.imageView = images.color_view[i];
                color.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
                VkWriteDescriptorSet writes[2]{};
                writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                writes[0].dstSet = flow_input_set_[i];
                writes[0].dstBinding = 0;
                writes[0].descriptorCount = 1;
                writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                writes[0].pImageInfo = &color;
                writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                writes[1].dstSet = flow_input_set_[i];
                writes[1].dstBinding = 1;
                writes[1].descriptorCount = 1;
                writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                writes[1].pImageInfo = &input[i];
                vkUpdateDescriptorSets(device_, 2, writes, 0, nullptr);
            }
            VkDescriptorImageInfo raw{};
            raw.imageView = images.flow_raw_uint_view;
            raw.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            VkDescriptorImageInfo mvec{};
            mvec.imageView = images.mvec_view;
            mvec.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            VkWriteDescriptorSet writes[2]{};
            writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[0].dstSet = flow_convert_set_;
            writes[0].dstBinding = 0;
            writes[0].descriptorCount = 1;
            writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            writes[0].pImageInfo = &raw;
            writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[1].dstSet = flow_convert_set_;
            writes[1].dstBinding = 1;
            writes[1].descriptorCount = 1;
            writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            writes[1].pImageInfo = &mvec;
            vkUpdateDescriptorSets(device_, 2, writes, 0, nullptr);
        }
    }

    if (!create_ngx_feature(cmd, images, error)) return false;
    available_ = true;
    log::info("ngx: DLSS-G feature ready {}x{}, max={}X", images.width,
              images.height, max_multiplier_);
    return true;
#endif
}

bool FrameGenerator::create_ngx_feature(VkCommandBuffer cmd,
                                        const MfgImages& images,
                                        std::string& error) {
#if !defined(NRVIEWER_HAVE_NGX)
    (void)cmd;
    error = "built without the NVIDIA DLSS SDK";
    return false;
#else
    auto* params = reinterpret_cast<NVSDK_NGX_Parameter*>(ngx_params_);
    NVSDK_NGX_DLSSG_Create_Params create{};
    create.Width = images.width;
    create.Height = images.height;
    create.NativeBackbufferFormat =
        static_cast<unsigned int>(VK_FORMAT_R16G16B16A16_SFLOAT);
    create.RenderWidth = create.Width;
    create.RenderHeight = create.Height;
    create.DynamicResolutionScaling = false;

    NVSDK_NGX_Handle* handle = nullptr;
    NVSDK_NGX_Result result = NGX_VK_CREATE_DLSSG(
        cmd, 0, 0, &handle, params, &create);
    if (NVSDK_NGX_FAILED(result) || handle == nullptr) {
        error = std::format("NGX_VK_CREATE_DLSSG: {}",
                            static_cast<int>(result));
        return false;
    }
    ngx_feature_ = handle;

    unsigned int init_result = 0;
    NVSDK_NGX_Parameter_GetUI(
        params, NVSDK_NGX_Parameter_FrameGeneration_FeatureInitResult,
        &init_result);
    if (NVSDK_NGX_FAILED(init_result)) {
        error = std::format("DLSS-G feature init result {}",
                            static_cast<int>(init_result));
        NVSDK_NGX_VULKAN_ReleaseFeature(handle);
        ngx_feature_ = nullptr;
        return false;
    }
    return true;
#endif
}

void FrameGenerator::prepare(VkCommandBuffer cmd, const MfgImages& images,
                             std::uint32_t color_index, bool hdr) {
    if (images.depth == VK_NULL_HANDLE) return;

    VkImageMemoryBarrier depth_before{};
    depth_before.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    depth_before.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    depth_before.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    depth_before.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    depth_before.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    depth_before.image = images.depth;
    depth_before.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    depth_before.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT |
                                 VK_ACCESS_MEMORY_WRITE_BIT;
    depth_before.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &depth_before);
    VkClearDepthStencilValue clear{1.0f, 0};
    VkImageSubresourceRange range{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    vkCmdClearDepthStencilImage(cmd, images.depth, VK_IMAGE_LAYOUT_GENERAL,
                                &clear, 1, &range);
    VkImageMemoryBarrier depth_after = depth_before;
    depth_after.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    depth_after.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &depth_after);

    if (!flow_available_ || images.flow_input[color_index] == VK_NULL_HANDLE) {
        return;
    }

    VkImageMemoryBarrier color_barrier{};
    color_barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    color_barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    color_barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    color_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    color_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    color_barrier.image = images.color[color_index];
    color_barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    color_barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT |
                                  VK_ACCESS_SHADER_READ_BIT;
    color_barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &color_barrier);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                      flow_input_pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                            flow_input_pipeline_layout_, 0, 1,
                            &flow_input_set_[color_index], 0, nullptr);
    struct {
        std::uint32_t width;
        std::uint32_t height;
        std::uint32_t hdr;
    } push{images.width, images.height, hdr ? 1u : 0u};
    vkCmdPushConstants(cmd, flow_input_pipeline_layout_,
                       VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(cmd, (images.width + 7) / 8, (images.height + 7) / 8, 1);

    VkImageMemoryBarrier flow_ready{};
    flow_ready.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    flow_ready.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    flow_ready.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    flow_ready.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    flow_ready.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    flow_ready.image = images.flow_input[color_index];
    flow_ready.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    flow_ready.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    flow_ready.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &flow_ready);

    if (images.flow_raw != VK_NULL_HANDLE) {
        VkImageMemoryBarrier flow_out{};
        flow_out.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        flow_out.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        flow_out.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        flow_out.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        flow_out.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        flow_out.image = images.flow_raw;
        flow_out.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        flow_out.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT |
                                 VK_ACCESS_SHADER_WRITE_BIT;
        flow_out.dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr,
                             0, nullptr, 1, &flow_out);
    }
}

bool FrameGenerator::run_flow(VkCommandBuffer cmd, const MfgImages& images,
                              std::uint32_t current_index,
                              std::uint32_t previous_index,
                              std::string& error) {
    if (!flow_available_ || flow_session_ == VK_NULL_HANDLE ||
        bind_flow_image_ == nullptr || cmd_flow_execute_ == nullptr ||
        images.flow_input[current_index] == VK_NULL_HANDLE ||
        images.flow_input[previous_index] == VK_NULL_HANDLE ||
        images.flow_raw == VK_NULL_HANDLE) {
        return false;
    }
    const VkResult ref = bind_flow_image_(
        device_, flow_session_,
        VK_OPTICAL_FLOW_SESSION_BINDING_POINT_REFERENCE_NV,
        images.flow_input_view[previous_index], VK_IMAGE_LAYOUT_GENERAL);
    const VkResult input = bind_flow_image_(
        device_, flow_session_,
        VK_OPTICAL_FLOW_SESSION_BINDING_POINT_INPUT_NV,
        images.flow_input_view[current_index], VK_IMAGE_LAYOUT_GENERAL);
    const VkResult out = bind_flow_image_(
        device_, flow_session_,
        VK_OPTICAL_FLOW_SESSION_BINDING_POINT_FLOW_VECTOR_NV,
        images.flow_raw_view, VK_IMAGE_LAYOUT_GENERAL);
    if (ref != VK_SUCCESS || input != VK_SUCCESS || out != VK_SUCCESS) {
        flow_available_ = false;
        error = "vkBindOpticalFlowSessionImageNV failed";
        return false;
    }
    VkOpticalFlowExecuteInfoNV execute{};
    execute.sType = VK_STRUCTURE_TYPE_OPTICAL_FLOW_EXECUTE_INFO_NV;
    cmd_flow_execute_(cmd, flow_session_, &execute);
    return true;
}

void FrameGenerator::finish_flow(VkCommandBuffer cmd, const MfgImages& images,
                                 bool flow_ran) {
    if (images.mvec == VK_NULL_HANDLE) return;
    if (!flow_ran) {
        VkImageMemoryBarrier before{};
        before.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        before.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        before.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        before.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        before.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        before.image = images.mvec;
        before.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        before.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT |
                               VK_ACCESS_MEMORY_WRITE_BIT;
        before.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &before);
        VkClearColorValue clear{};
        clear.float32[0] = 0.0f;
        clear.float32[1] = 0.0f;
        clear.float32[2] = 0.0f;
        clear.float32[3] = 1.0f;
        VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, images.mvec, VK_IMAGE_LAYOUT_GENERAL, &clear,
                             1, &range);
        VkImageMemoryBarrier after = before;
        after.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        after.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr,
                             0, nullptr, 1, &after);
        return;
    }

    if (images.flow_raw == VK_NULL_HANDLE || flow_convert_set_ == VK_NULL_HANDLE) {
        return;
    }
    VkImageMemoryBarrier raw_ready{};
    raw_ready.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    raw_ready.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    raw_ready.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    raw_ready.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    raw_ready.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    raw_ready.image = images.flow_raw;
    raw_ready.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    raw_ready.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    raw_ready.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &raw_ready);

    VkImageMemoryBarrier mvec_ready{};
    mvec_ready.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    mvec_ready.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    mvec_ready.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    mvec_ready.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    mvec_ready.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    mvec_ready.image = images.mvec;
    mvec_ready.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    mvec_ready.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT |
                               VK_ACCESS_MEMORY_WRITE_BIT;
    mvec_ready.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &mvec_ready);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                      flow_format_ == VK_FORMAT_R16G16_SFIXED5_NV
                          ? flow_convert_fixed5_pipeline_
                          : flow_convert_float_pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                            flow_convert_pipeline_layout_, 0, 1,
                            &flow_convert_set_, 0, nullptr);
    struct {
        std::uint32_t grid;
        std::uint32_t srcW;
        std::uint32_t srcH;
        std::uint32_t dstW;
        std::uint32_t dstH;
        float deadzone;
    } push{flow_grid_,
           images.flow_width,
           images.flow_height,
           images.width,
           images.height,
           0.5f};
    vkCmdPushConstants(cmd, flow_convert_pipeline_layout_,
                       VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(cmd, (images.width + 7) / 8, (images.height + 7) / 8, 1);

    VkImageMemoryBarrier mvec_after = mvec_ready;
    mvec_after.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mvec_after.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &mvec_after);
}

bool FrameGenerator::evaluate(VkCommandBuffer cmd, const MfgImages& images,
                              std::uint32_t color_index, bool hdr,
                              std::uint32_t multiplier, std::string& error) {
#if !defined(NRVIEWER_HAVE_NGX)
    (void)cmd;
    (void)images;
    (void)color_index;
    (void)hdr;
    (void)multiplier;
    error = "built without the NVIDIA DLSS SDK";
    return false;
#else
    if (!available_ || ngx_feature_ == nullptr || multiplier < 2) return true;
    if (images.color[color_index] == VK_NULL_HANDLE ||
        images.mvec == VK_NULL_HANDLE || images.depth == VK_NULL_HANDLE ||
        images.generated[0] == VK_NULL_HANDLE) {
        error = "DLSS-G resources are incomplete";
        return false;
    }
    auto* params = reinterpret_cast<NVSDK_NGX_Parameter*>(ngx_params_);
    auto* feature = reinterpret_cast<NVSDK_NGX_Handle*>(ngx_feature_);
    const std::uint32_t total = std::min<std::uint32_t>(
        multiplier, max_multiplier_);
    // SDK semantics: multiFrameCount is the number of *intermediate* frames
    // (1 = 2X, 2 = 3X), not the total multiplier.
    const std::uint32_t intermediate = total - 1;

    for (std::uint32_t index = 1; index <= intermediate; ++index) {
        NVSDK_NGX_Resource_VK color = NVSDK_NGX_Create_ImageView_Resource_VK(
            images.color_view[color_index], images.color[color_index],
            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}, images.color_format,
            images.width, images.height, false);
        NVSDK_NGX_Resource_VK mvec = NVSDK_NGX_Create_ImageView_Resource_VK(
            images.mvec_view, images.mvec,
            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
            VK_FORMAT_R16G16_SFLOAT, images.width, images.height, false);
        NVSDK_NGX_Resource_VK depth = NVSDK_NGX_Create_ImageView_Resource_VK(
            images.depth_view, images.depth,
            {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}, VK_FORMAT_D32_SFLOAT,
            images.width, images.height, false);
        NVSDK_NGX_Resource_VK output = NVSDK_NGX_Create_ImageView_Resource_VK(
            images.generated_view[index - 1], images.generated[index - 1],
            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}, images.color_format,
            images.width, images.height, true);

        NVSDK_NGX_VK_DLSSG_Eval_Params resources{};
        resources.pBackbuffer = &color;
        resources.pDepth = &depth;
        resources.pMVecs = &mvec;
        resources.pOutputInterpFrame = &output;

        NVSDK_NGX_DLSSG_Opt_Eval_Params eval{};
        eval.multiFrameCount = intermediate;
        eval.multiFrameIndex = index;
        for (std::uint32_t row = 0; row < 4; ++row) {
            for (std::uint32_t col = 0; col < 4; ++col) {
                const float value = row == col ? 1.0f : 0.0f;
                eval.cameraViewToClip[row][col] = value;
                eval.clipToCameraView[row][col] = value;
                eval.clipToLensClip[row][col] = value;
                eval.clipToPrevClip[row][col] = value;
                eval.prevClipToClip[row][col] = value;
            }
        }
        eval.jitterOffset[0] = 0.0f;
        eval.jitterOffset[1] = 0.0f;
        // NVOF returns pixel displacement; DLSS-G expects motion vectors
        // normalized to [-1, 1].
        eval.mvecScale[0] = 1.0f / static_cast<float>(images.width);
        eval.mvecScale[1] = 1.0f / static_cast<float>(images.height);
        eval.cameraPinholeOffset[0] = 0.0f;
        eval.cameraPinholeOffset[1] = 0.0f;
        eval.cameraPos[0] = 0.0f;
        eval.cameraPos[1] = 0.0f;
        eval.cameraPos[2] = 0.0f;
        eval.cameraUp[0] = 0.0f;
        eval.cameraUp[1] = 1.0f;
        eval.cameraUp[2] = 0.0f;
        eval.cameraRight[0] = 1.0f;
        eval.cameraRight[1] = 0.0f;
        eval.cameraRight[2] = 0.0f;
        eval.cameraFwd[0] = 0.0f;
        eval.cameraFwd[1] = 0.0f;
        eval.cameraFwd[2] = -1.0f;
        eval.cameraNear = 0.1f;
        eval.cameraFar = 1000.0f;
        eval.cameraFOV = 1.0f;
        eval.cameraAspectRatio = static_cast<float>(images.width) /
                                 static_cast<float>(images.height);
        eval.colorBuffersHDR = hdr;
        eval.depthInverted = false;
        eval.cameraMotionIncluded = true;
        eval.reset = reset_pending_;
        eval.automodeOverrideReset = false;
        eval.notRenderingGameFrames = false;
        eval.orthoProjection = false;
        eval.motionVectorsInvalidValue = 0.0f;
        eval.motionVectorsDilated = false;
        eval.menuDetectionEnabled = false;
        eval.mvecsSubrectSize = {images.width, images.height};
        eval.depthSubrectSize = {images.width, images.height};
        eval.backbufferSubrectSize = {images.width, images.height};
        eval.outputInterpSubrectSize = {images.width, images.height};
        eval.outputRealSubrectSize = {images.width, images.height};

        const NVSDK_NGX_Result result = NGX_VK_EVALUATE_DLSSG(
            cmd, feature, params, &resources, &eval);
        if (NVSDK_NGX_FAILED(result)) {
            available_ = false;
            error = std::format("NGX_VK_EVALUATE_DLSSG: {}",
                                static_cast<int>(result));
            return false;
        }
    }
    reset_pending_ = false;

    VkImageMemoryBarrier ready{};
    ready.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    ready.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    ready.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    ready.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ready.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ready.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    ready.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    ready.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
    for (std::uint32_t i = 0; i < intermediate; ++i) {
        ready.image = images.generated[i];
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr,
                             0, nullptr, 1, &ready);
    }
    ready.image = images.color[color_index];
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &ready);
    return true;
#endif
}

void FrameGenerator::destroy_pipelines() {
    if (flow_input_pipeline_ != VK_NULL_HANDLE) {
        vkDestroyPipeline(device_, flow_input_pipeline_, nullptr);
        flow_input_pipeline_ = VK_NULL_HANDLE;
    }
    if (flow_convert_fixed5_pipeline_ != VK_NULL_HANDLE) {
        vkDestroyPipeline(device_, flow_convert_fixed5_pipeline_, nullptr);
        flow_convert_fixed5_pipeline_ = VK_NULL_HANDLE;
    }
    if (flow_convert_float_pipeline_ != VK_NULL_HANDLE) {
        vkDestroyPipeline(device_, flow_convert_float_pipeline_, nullptr);
        flow_convert_float_pipeline_ = VK_NULL_HANDLE;
    }
    if (flow_pool_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(device_, flow_pool_, nullptr);
        flow_pool_ = VK_NULL_HANDLE;
        flow_input_set_[0] = VK_NULL_HANDLE;
        flow_input_set_[1] = VK_NULL_HANDLE;
        flow_convert_set_ = VK_NULL_HANDLE;
    }
    if (flow_input_pipeline_layout_ != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(device_, flow_input_pipeline_layout_, nullptr);
        flow_input_pipeline_layout_ = VK_NULL_HANDLE;
    }
    if (flow_convert_pipeline_layout_ != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(device_, flow_convert_pipeline_layout_, nullptr);
        flow_convert_pipeline_layout_ = VK_NULL_HANDLE;
    }
    if (flow_input_layout_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(device_, flow_input_layout_, nullptr);
        flow_input_layout_ = VK_NULL_HANDLE;
    }
    if (flow_convert_layout_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(device_, flow_convert_layout_, nullptr);
        flow_convert_layout_ = VK_NULL_HANDLE;
    }
}

void FrameGenerator::destroy_flow() {
    if (flow_session_ != VK_NULL_HANDLE && destroy_flow_session_ != nullptr) {
        destroy_flow_session_(device_, flow_session_, nullptr);
        flow_session_ = VK_NULL_HANDLE;
    }
}

void FrameGenerator::shutdown() {
    if (device_ != VK_NULL_HANDLE) vkDeviceWaitIdle(device_);
    destroy_flow();
    destroy_pipelines();
#if defined(NRVIEWER_HAVE_NGX)
    if (ngx_feature_ != nullptr) {
        NVSDK_NGX_VULKAN_ReleaseFeature(
            reinterpret_cast<NVSDK_NGX_Handle*>(ngx_feature_));
        ngx_feature_ = nullptr;
    }
    if (ngx_params_ != nullptr) {
        NVSDK_NGX_VULKAN_DestroyParameters(
            reinterpret_cast<NVSDK_NGX_Parameter*>(ngx_params_));
        ngx_params_ = nullptr;
    }
    // Capability parameters are owned by NGX; do not destroy them.
    ngx_caps_ = nullptr;
    if (ngx_initialized_) {
        NVSDK_NGX_VULKAN_Shutdown1(device_);
        ngx_initialized_ = false;
    }
#endif
    available_ = false;
    device_ = VK_NULL_HANDLE;
    physical_ = VK_NULL_HANDLE;
    instance_ = VK_NULL_HANDLE;
}

}  // namespace nrviewer
