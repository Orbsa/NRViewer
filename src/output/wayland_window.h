#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <wayland-client.h>

struct xdg_surface;
struct xdg_toplevel;
struct xdg_wm_base;
struct wl_buffer;
struct wl_pointer;
struct wl_shm;
struct wl_shm_pool;
struct wl_subcompositor;
struct wl_subsurface;

namespace nrviewer {

enum class KeyAction {
    Quit,
    Fullscreen,
    ToggleInfo,
    CycleMfg,
    VolumeDown,
    VolumeUp,
    Mute,
    Pause,
};

class WaylandWindow {
  public:
    WaylandWindow();
    ~WaylandWindow();

    WaylandWindow(const WaylandWindow&) = delete;
    WaylandWindow& operator=(const WaylandWindow&) = delete;

    bool create(const std::string& output_name, bool fullscreen,
                std::string& error);
    void poll_events(int timeout_ms);
    void flush();

    wl_display* display() const { return display_; }
    wl_surface* surface() const { return surface_; }
    wl_output* output() const { return desired_output_; }

    std::uint32_t width() const { return width_; }
    std::uint32_t height() const { return height_; }
    bool configured() const { return configured_; }
    bool should_close() const { return close_; }

    void set_title(const std::string& title);
    void toggle_fullscreen();
    void request_close() { close_ = true; }
    void set_key_handler(std::function<void(KeyAction)> handler) {
        key_handler_ = std::move(handler);
    }
    void show_osd(const std::string& text);
    void hide_osd();

  private:
    struct Output {
        wl_output* proxy = nullptr;
        std::string name;
        std::int32_t x = 0;
        std::int32_t y = 0;
        std::int32_t width = 0;
        std::int32_t height = 0;
    };

    static void registry_global(void* data, wl_registry* registry,
                                std::uint32_t name, const char* interface,
                                std::uint32_t version);
    static void registry_global_remove(void* data, wl_registry* registry,
                                       std::uint32_t name);
    static void wm_ping(void* data, xdg_wm_base* wm_base, std::uint32_t serial);
    static void surface_configure(void* data, xdg_surface* surface,
                                  std::uint32_t serial);
    static void toplevel_configure(void* data, xdg_toplevel* toplevel,
                                   std::int32_t width, std::int32_t height,
                                   wl_array* states);
    static void toplevel_close(void* data, xdg_toplevel* toplevel);
    static void toplevel_bounds(void* data, xdg_toplevel* toplevel,
                                std::int32_t width, std::int32_t height);
    static void toplevel_capabilities(void* data, xdg_toplevel* toplevel,
                                      wl_array* capabilities);
    static void seat_capabilities(void* data, wl_seat* seat,
                                  std::uint32_t capabilities);
    static void seat_name(void* data, wl_seat* seat, const char* name);
    static void pointer_enter(void* data, wl_pointer* pointer,
                              std::uint32_t serial, wl_surface* surface,
                              wl_fixed_t surface_x, wl_fixed_t surface_y);
    static void pointer_leave(void* data, wl_pointer* pointer,
                              std::uint32_t serial, wl_surface* surface);
    static void pointer_motion(void* data, wl_pointer* pointer,
                               std::uint32_t time, wl_fixed_t surface_x,
                               wl_fixed_t surface_y);
    static void pointer_button(void* data, wl_pointer* pointer,
                               std::uint32_t serial, std::uint32_t time,
                               std::uint32_t button, std::uint32_t state);
    static void pointer_axis(void* data, wl_pointer* pointer, std::uint32_t time,
                             std::uint32_t axis, wl_fixed_t value);
    static void pointer_frame(void* data, wl_pointer* pointer);
    static void pointer_axis_source(void* data, wl_pointer* pointer,
                                    std::uint32_t source);
    static void pointer_axis_stop(void* data, wl_pointer* pointer,
                                  std::uint32_t time, std::uint32_t axis);
    static void pointer_axis_discrete(void* data, wl_pointer* pointer,
                                      std::uint32_t axis, std::int32_t discrete);
    static void shm_format(void* data, wl_shm* shm, std::uint32_t format);
    static void osd_buffer_release(void* data, wl_buffer* buffer);
    static void keyboard_keymap(void* data, wl_keyboard* keyboard,
                                std::uint32_t format, int fd,
                                std::uint32_t size);
    static void keyboard_enter(void* data, wl_keyboard* keyboard,
                               std::uint32_t serial, wl_surface* surface,
                               wl_array* keys);
    static void keyboard_leave(void* data, wl_keyboard* keyboard,
                               std::uint32_t serial, wl_surface* surface);
    static void keyboard_key(void* data, wl_keyboard* keyboard,
                             std::uint32_t serial, std::uint32_t time,
                             std::uint32_t key, std::uint32_t state);
    static void keyboard_modifiers(void* data, wl_keyboard* keyboard,
                                   std::uint32_t serial, std::uint32_t mods_depressed,
                                   std::uint32_t mods_latched,
                                   std::uint32_t mods_locked,
                                   std::uint32_t group);
    static void keyboard_repeat(void* data, wl_keyboard* keyboard,
                                std::int32_t rate, std::int32_t delay);
    static void output_geometry(void* data, wl_output* output,
                                std::int32_t x, std::int32_t y,
                                std::int32_t physical_width,
                                std::int32_t physical_height,
                                std::int32_t subpixel,
                                const char* make, const char* model,
                                std::int32_t transform);
    static void output_mode(void* data, wl_output* output, std::uint32_t flags,
                            std::int32_t width, std::int32_t height,
                            std::int32_t refresh);
    static void output_done(void* data, wl_output* output);
    static void output_scale(void* data, wl_output* output, std::int32_t factor);
    static void output_name(void* data, wl_output* output, const char* name);
    static void output_description(void* data, wl_output* output,
                                   const char* description);

    wl_display* display_ = nullptr;
    wl_registry* registry_ = nullptr;
    wl_compositor* compositor_ = nullptr;
    xdg_wm_base* wm_base_ = nullptr;
    wl_surface* surface_ = nullptr;
    xdg_surface* xdg_surface_ = nullptr;
    xdg_toplevel* toplevel_ = nullptr;
    wl_seat* seat_ = nullptr;
    wl_keyboard* keyboard_ = nullptr;
    wl_pointer* pointer_ = nullptr;
    wl_shm* shm_ = nullptr;
    wl_subcompositor* subcompositor_ = nullptr;
    wl_surface* osd_surface_ = nullptr;
    wl_subsurface* osd_subsurface_ = nullptr;
    struct OsdBuffer {
        wl_buffer* buffer = nullptr;
        wl_shm_pool* pool = nullptr;
        int fd = -1;
        void* data = nullptr;
        std::size_t size = 0;
        std::uint32_t stride = 0;
        bool busy = false;
    };
    std::array<OsdBuffer, 2> osd_buffers_{};
    std::size_t osd_next_ = 0;
    bool osd_visible_ = false;
    std::function<void(KeyAction)> key_handler_;
    std::array<bool, 256> keys_down_{};
    std::vector<Output> outputs_;
    wl_output* desired_output_ = nullptr;
    std::string desired_output_name_;
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    bool configured_ = false;
    bool close_ = false;
    bool fullscreen_ = false;
    bool fullscreen_applied_ = false;
};

}  // namespace nrviewer
