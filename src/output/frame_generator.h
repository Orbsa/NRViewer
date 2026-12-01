#pragma once

#include <cstdint>
#include <string>

#include <vulkan/vulkan.h>

namespace nrviewer {

// Images owned by VulkanRenderer and written by DLSS-G / NVOF.
struct MfgImages {
    VkImage color[2]{};
    VkImageView color_view[2]{};
    VkFormat color_format = VK_FORMAT_R16G16B16A16_SFLOAT;

    VkImage generated[2]{};
    VkImageView generated_view[2]{};

    VkImage mvec{};
    VkImageView mvec_view{};

    VkImage depth{};
    VkImageView depth_view{};

    VkImage flow_input[2]{};
    VkImageView flow_input_view[2]{};

    VkImage flow_raw{};
    VkImageView flow_raw_view{};
    VkImageView flow_raw_uint_view{};

    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t flow_width = 0;
    std::uint32_t flow_height = 0;
};

// Owns the NGX DLSS-G feature, the NVOF session, and the two compute passes
// that bridge the viewer's FP16 color and the frame generator's RGBA8 / mvec
// resources. Command recording only; queue submission stays in the renderer.
class FrameGenerator {
  public:
    FrameGenerator();
    ~FrameGenerator();

    FrameGenerator(const FrameGenerator&) = delete;
    FrameGenerator& operator=(const FrameGenerator&) = delete;

    bool initialize(VkInstance instance, VkPhysicalDevice physical,
                    VkDevice device, VkQueue graphics_queue,
                    std::uint32_t graphics_family, VkQueue optical_queue,
                    std::uint32_t optical_family, const char* runtime_dir,
                    std::string& error);

    // Query NVOF formats and grid for this size. Safe to call without NGX.
    bool select_flow(std::uint32_t width, std::uint32_t height);

    // Build flow pipelines, create the NVOF session and create the NGX feature.
    // The command buffer is submitted and waited on by the renderer.
    bool configure(const MfgImages& images, VkCommandBuffer cmd,
                   std::string& error);

    // Clear depth and convert the current color image to the flow input.
    void prepare(VkCommandBuffer cmd, const MfgImages& images,
                 std::uint32_t color_index, bool hdr);

    // Bind the session images and record NVOF execution.
    bool run_flow(VkCommandBuffer cmd, const MfgImages& images,
                  std::uint32_t current_index, std::uint32_t previous_index,
                  std::string& error);

    // Convert the raw flow to mvec. When no flow ran, clear mvec to zero.
    void finish_flow(VkCommandBuffer cmd, const MfgImages& images,
                     bool flow_ran);

    // Generate multiplier-1 intermediate frames. Caller presents generated
    // frames first, then the source.
    bool evaluate(VkCommandBuffer cmd, const MfgImages& images,
                  std::uint32_t color_index, bool hdr, std::uint32_t multiplier,
                  std::string& error);

    bool available() const { return available_; }
    bool flow_available() const { return flow_available_; }
    std::uint32_t max_multiplier() const { return max_multiplier_; }
    VkFormat flow_input_format() const { return flow_input_format_; }
    VkFormat flow_format() const { return flow_format_; }
    std::uint32_t flow_grid() const { return flow_grid_; }

    void reset_history() { reset_pending_ = true; }
    void shutdown();

  private:
    bool create_flow_pipelines(std::string& error);
    bool create_ngx_feature(VkCommandBuffer cmd, const MfgImages& images,
                            std::string& error);
    void destroy_flow();
    void destroy_pipelines();

    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue graphics_queue_ = VK_NULL_HANDLE;
    std::uint32_t graphics_family_ = 0;
    VkQueue optical_queue_ = VK_NULL_HANDLE;
    std::uint32_t optical_family_ = UINT32_MAX;

    PFN_vkCreateOpticalFlowSessionNV create_flow_session_ = nullptr;
    PFN_vkDestroyOpticalFlowSessionNV destroy_flow_session_ = nullptr;
    PFN_vkBindOpticalFlowSessionImageNV bind_flow_image_ = nullptr;
    PFN_vkCmdOpticalFlowExecuteNV cmd_flow_execute_ = nullptr;
    PFN_vkGetPhysicalDeviceOpticalFlowImageFormatsNV query_flow_formats_ =
        nullptr;

    VkOpticalFlowSessionNV flow_session_ = VK_NULL_HANDLE;
    VkFormat flow_input_format_ = VK_FORMAT_UNDEFINED;
    VkFormat flow_format_ = VK_FORMAT_UNDEFINED;
    std::uint32_t flow_grid_ = 1;
    std::uint32_t flow_width_ = 0;
    std::uint32_t flow_height_ = 0;
    bool flow_available_ = false;

    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout flow_input_layout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout flow_convert_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool flow_pool_ = VK_NULL_HANDLE;
    VkDescriptorSet flow_input_set_[2]{VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkDescriptorSet flow_convert_set_ = VK_NULL_HANDLE;
    VkPipelineLayout flow_input_pipeline_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout flow_convert_pipeline_layout_ = VK_NULL_HANDLE;
    VkPipeline flow_input_pipeline_ = VK_NULL_HANDLE;
    VkPipeline flow_convert_fixed5_pipeline_ = VK_NULL_HANDLE;
    VkPipeline flow_convert_float_pipeline_ = VK_NULL_HANDLE;

    bool ngx_initialized_ = false;
    void* ngx_caps_ = nullptr;
    void* ngx_params_ = nullptr;
    void* ngx_feature_ = nullptr;
    bool available_ = false;
    std::uint32_t max_multiplier_ = 1;
    bool reset_pending_ = true;
};

}  // namespace nrviewer
