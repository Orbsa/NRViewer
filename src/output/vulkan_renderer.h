#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <vulkan/vulkan.h>

#include "output/frame_generator.h"
#include "output/vfg_generator.h"
#include "output/video_frame.h"

struct wl_display;
struct wl_surface;

namespace nrviewer {

class VulkanRenderer {
  public:
    VulkanRenderer();
    ~VulkanRenderer();

    VulkanRenderer(const VulkanRenderer&) = delete;
    VulkanRenderer& operator=(const VulkanRenderer&) = delete;

    bool initialize(wl_display* display, wl_surface* surface, bool want_hdr,
                    bool enable_mfg, std::string& error);
    bool resize(std::uint32_t width, std::uint32_t height, std::string& error);
    bool render(const VideoFrame& frame, std::string& error);
    void shutdown();

    bool hdr_output() const { return hdr_output_; }
    bool swapchain_dirty() const { return swapchain_dirty_; }
    std::uint32_t width() const { return extent_.width; }
    std::uint32_t height() const { return extent_.height; }
    std::uint64_t frames_presented() const { return frames_presented_; }

    bool mfg_available() const { return mfg_available_; }
    int mfg_mode() const { return mfg_mode_; }
    int mfg_max_mode() const { return mfg_max_mode_; }
    void set_mfg_mode(int mode);
    bool prepare_source(std::uint32_t width, std::uint32_t height,
                        std::string& error) {
        return ensure_images(width, height, error);
    }

  private:
    struct Image2D {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };

    bool create_instance(std::string& error);
    bool create_device(wl_display* display, wl_surface* surface,
                       std::string& error);
    bool create_swapchain(std::uint32_t width, std::uint32_t height,
                          std::string& error);
    void destroy_swapchain();
    bool ensure_images(std::uint32_t width, std::uint32_t height,
                       std::string& error);
    void destroy_images();
    bool create_image(Image2D& out, VkFormat format, std::uint32_t width,
                      std::uint32_t height, VkImageUsageFlags usage,
                      VkFormat view_format, bool optical_flow,
                      bool concurrent, bool mutable_format,
                      std::string& error);
    bool create_compute_pipeline(std::string& error);
    bool create_present_pipeline(std::string& error);
    void destroy_present_pipeline();
    bool set_hdr_metadata();
    bool present_image(VkImageView view, std::uint32_t source_mode,
                       std::string& error);
    VkDescriptorSet present_set_for(VkImageView view) const;
    bool ensure_vfg_images(std::uint32_t width, std::uint32_t height,
                           bool hdr, std::string& error);
    bool upload_vfg(const VfgFrameView& frame, std::string& error);
    bool render_vfg(const VideoFrame& frame, std::string& error);

    VkInstance instance_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    std::uint32_t queue_family_ = 0;
    VkQueue optical_queue_ = VK_NULL_HANDLE;
    std::uint32_t optical_queue_family_ = UINT32_MAX;

    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    std::vector<VkImage> swapchain_images_;
    std::vector<VkImageView> swapchain_views_;
    VkFormat swapchain_format_ = VK_FORMAT_UNDEFINED;
    VkExtent2D extent_{};
    bool hdr_output_ = false;
    bool swapchain_dirty_ = false;

    VkCommandPool command_pool_ = VK_NULL_HANDLE;
    VkCommandPool optical_pool_ = VK_NULL_HANDLE;
    VkCommandBuffer command_buffer_ = VK_NULL_HANDLE;
    VkCommandBuffer optical_command_buffer_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    VkFence optical_fence_ = VK_NULL_HANDLE;
    VkSemaphore acquire_semaphore_ = VK_NULL_HANDLE;
    VkSemaphore flow_ready_semaphore_ = VK_NULL_HANDLE;
    VkSemaphore flow_done_semaphore_ = VK_NULL_HANDLE;
    std::vector<VkSemaphore> render_semaphores_;

    VkBuffer input_buffer_ = VK_NULL_HANDLE;
    VkDeviceMemory input_memory_ = VK_NULL_HANDLE;
    void* input_mapped_ = nullptr;
    VkDeviceSize input_capacity_ = 0;

    Image2D color_images_[2]{};
    Image2D generated_images_[2]{};
    Image2D mvec_image_{};
    Image2D depth_image_{};
    Image2D flow_input_images_[2]{};
    Image2D flow_raw_image_{};
    VkImageView flow_raw_uint_view_ = VK_NULL_HANDLE;
    MfgImages mfg_images_{};
    std::uint32_t image_width_ = 0;
    std::uint32_t image_height_ = 0;
    std::uint32_t color_index_ = 0;
    std::uint32_t next_color_index_ = 1;
    bool has_previous_ = false;
    double last_source_timestamp_ = 0.0;
    double source_interval_s_ = 0.0;

    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout compute_layout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout present_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool descriptor_pool_ = VK_NULL_HANDLE;
    VkDescriptorSet compute_sets_[2]{VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkDescriptorSet present_sets_[5]{};
    VkImageView present_views_[5]{};

    VfgGenerator vfg_;
    bool mfg_requested_ = false;
    bool vfg_available_ = false;
    bool vfg_hdr_ = false;
    Image2D vfg_image_{};
    VkFormat vfg_format_ = VK_FORMAT_UNDEFINED;
    VkBuffer vfg_staging_ = VK_NULL_HANDLE;
    VkDeviceMemory vfg_staging_memory_ = VK_NULL_HANDLE;
    void* vfg_staging_mapped_ = nullptr;
    VkDeviceSize vfg_staging_size_ = 0;
    bool vfg_image_initialized_ = false;

    VkPipeline compute_pipeline_ = VK_NULL_HANDLE;
    VkPipelineLayout compute_pipeline_layout_ = VK_NULL_HANDLE;
    VkPipeline present_pipeline_ = VK_NULL_HANDLE;
    VkPipelineLayout present_pipeline_layout_ = VK_NULL_HANDLE;

    FrameGenerator frame_generator_;
    bool mfg_supported_ = false;
    bool mfg_available_ = false;
    int mfg_mode_ = 0;
    int mfg_max_mode_ = 0;

    bool want_hdr_ = false;
    PFN_vkSetHdrMetadataEXT set_hdr_metadata_ = nullptr;
    std::uint64_t frames_presented_ = 0;
};

}  // namespace nrviewer
