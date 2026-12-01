#include "output/wayland_window.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <format>
#include <string>
#include <vector>

#include <cairo/cairo.h>
#include <fcntl.h>
#include <linux/memfd.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>

#include "log.h"
#include "xdg-shell-client-protocol.h"

namespace nrviewer {

namespace {

constexpr std::uint32_t kFallbackWidth = 3840;
constexpr std::uint32_t kFallbackHeight = 2160;

}

WaylandWindow::WaylandWindow() = default;

WaylandWindow::~WaylandWindow() {
    for (OsdBuffer& buffer : osd_buffers_) {
        if (buffer.buffer != nullptr) wl_buffer_destroy(buffer.buffer);
        if (buffer.pool != nullptr) wl_shm_pool_destroy(buffer.pool);
        if (buffer.data != nullptr) munmap(buffer.data, buffer.size);
        if (buffer.fd >= 0) close(buffer.fd);
        buffer = {};
    }
    if (osd_subsurface_ != nullptr) wl_subsurface_destroy(osd_subsurface_);
    if (osd_surface_ != nullptr) wl_surface_destroy(osd_surface_);
    if (pointer_ != nullptr) wl_pointer_destroy(pointer_);
    if (keyboard_ != nullptr) wl_keyboard_destroy(keyboard_);
    if (seat_ != nullptr) wl_seat_destroy(seat_);
    if (subcompositor_ != nullptr) wl_subcompositor_destroy(subcompositor_);
    if (shm_ != nullptr) wl_shm_destroy(shm_);
    for (Output& output : outputs_) {
        if (output.proxy != nullptr) wl_output_destroy(output.proxy);
    }
    if (toplevel_ != nullptr) xdg_toplevel_destroy(toplevel_);
    if (xdg_surface_ != nullptr) xdg_surface_destroy(xdg_surface_);
    if (surface_ != nullptr) wl_surface_destroy(surface_);
    if (wm_base_ != nullptr) xdg_wm_base_destroy(wm_base_);
    if (compositor_ != nullptr) wl_compositor_destroy(compositor_);
    if (registry_ != nullptr) wl_registry_destroy(registry_);
    if (display_ != nullptr) wl_display_disconnect(display_);
}

void WaylandWindow::registry_global(void* data, wl_registry* registry,
                                    std::uint32_t name, const char* interface,
                                    std::uint32_t version) {
    auto* self = static_cast<WaylandWindow*>(data);
    if (std::strcmp(interface, wl_compositor_interface.name) == 0) {
        self->compositor_ = static_cast<wl_compositor*>(
            wl_registry_bind(registry, name, &wl_compositor_interface,
                             std::min(version, 4u)));
    } else if (std::strcmp(interface, xdg_wm_base_interface.name) == 0) {
        self->wm_base_ = static_cast<xdg_wm_base*>(
            wl_registry_bind(registry, name, &xdg_wm_base_interface,
                             std::min(version, 5u)));
        static constexpr xdg_wm_base_listener listener = {wm_ping};
        xdg_wm_base_add_listener(self->wm_base_, &listener, self);
    } else if (std::strcmp(interface, wl_shm_interface.name) == 0) {
        self->shm_ = static_cast<wl_shm*>(
            wl_registry_bind(registry, name, &wl_shm_interface, 1));
        static constexpr wl_shm_listener listener = {shm_format};
        wl_shm_add_listener(self->shm_, &listener, self);
    } else if (std::strcmp(interface, wl_subcompositor_interface.name) == 0) {
        self->subcompositor_ = static_cast<wl_subcompositor*>(
            wl_registry_bind(registry, name, &wl_subcompositor_interface, 1));
    } else if (std::strcmp(interface, wl_seat_interface.name) == 0) {
        self->seat_ = static_cast<wl_seat*>(
            wl_registry_bind(registry, name, &wl_seat_interface,
                             std::min(version, 7u)));
        static constexpr wl_seat_listener listener = {seat_capabilities, seat_name};
        wl_seat_add_listener(self->seat_, &listener, self);
    } else if (std::strcmp(interface, wl_output_interface.name) == 0) {
        Output output;
        output.proxy = static_cast<wl_output*>(
            wl_registry_bind(registry, name, &wl_output_interface,
                             std::min(version, 4u)));
        self->outputs_.push_back(std::move(output));
        static constexpr wl_output_listener listener = {
            output_geometry, output_mode, output_done, output_scale, output_name,
            output_description,
        };
        wl_output_add_listener(self->outputs_.back().proxy, &listener, self);
    }
}

void WaylandWindow::registry_global_remove(void*, wl_registry*, std::uint32_t) {}

void WaylandWindow::wm_ping(void* data, xdg_wm_base* wm_base,
                            std::uint32_t serial) {
    auto* self = static_cast<WaylandWindow*>(data);
    xdg_wm_base_pong(wm_base, serial);
    self->flush();
}

void WaylandWindow::surface_configure(void* data, xdg_surface* surface,
                                      std::uint32_t serial) {
    auto* self = static_cast<WaylandWindow*>(data);
    xdg_surface_ack_configure(surface, serial);
    if (self->width_ == 0) self->width_ = kFallbackWidth;
    if (self->height_ == 0) self->height_ = kFallbackHeight;
    self->configured_ = true;
    if (self->fullscreen_ && !self->fullscreen_applied_) {
        xdg_toplevel_set_fullscreen(self->toplevel_, self->desired_output_);
        self->fullscreen_applied_ = true;
    }
    wl_surface_commit(self->surface_);
    self->flush();
    log::info("window configure: {}x{} fullscreen={}", self->width_,
              self->height_, self->fullscreen_ ? "yes" : "no");
}

void WaylandWindow::toplevel_configure(void* data, xdg_toplevel*,
                                       std::int32_t width, std::int32_t height,
                                       wl_array*) {
    auto* self = static_cast<WaylandWindow*>(data);
    if (width > 0) self->width_ = static_cast<std::uint32_t>(width);
    if (height > 0) self->height_ = static_cast<std::uint32_t>(height);
}

void WaylandWindow::toplevel_close(void* data, xdg_toplevel*) {
    auto* self = static_cast<WaylandWindow*>(data);
    self->close_ = true;
}

void WaylandWindow::toplevel_bounds(void*, xdg_toplevel*, std::int32_t,
                                    std::int32_t) {}

void WaylandWindow::toplevel_capabilities(void*, xdg_toplevel*, wl_array*) {}

void WaylandWindow::seat_capabilities(void* data, wl_seat* seat,
                                      std::uint32_t capabilities) {
    auto* self = static_cast<WaylandWindow*>(data);
    constexpr std::uint32_t kPointer = 0x01;
    constexpr std::uint32_t kKeyboard = 0x02;
    if ((capabilities & kKeyboard) != 0 && self->keyboard_ == nullptr) {
        self->keyboard_ = wl_seat_get_keyboard(seat);
        static constexpr wl_keyboard_listener listener = {
            keyboard_keymap, keyboard_enter, keyboard_leave, keyboard_key,
            keyboard_modifiers, keyboard_repeat,
        };
        wl_keyboard_add_listener(self->keyboard_, &listener, self);
    } else if ((capabilities & kKeyboard) == 0 && self->keyboard_ != nullptr) {
        wl_keyboard_destroy(self->keyboard_);
        self->keyboard_ = nullptr;
    }
    if ((capabilities & kPointer) != 0 && self->pointer_ == nullptr) {
        self->pointer_ = wl_seat_get_pointer(seat);
        static constexpr wl_pointer_listener listener = {
            pointer_enter, pointer_leave, pointer_motion, pointer_button,
            pointer_axis, pointer_frame, pointer_axis_source, pointer_axis_stop,
            pointer_axis_discrete, nullptr, nullptr, nullptr,
        };
        wl_pointer_add_listener(self->pointer_, &listener, self);
    } else if ((capabilities & kPointer) == 0 && self->pointer_ != nullptr) {
        wl_pointer_destroy(self->pointer_);
        self->pointer_ = nullptr;
    }
}

void WaylandWindow::seat_name(void*, wl_seat*, const char*) {}

void WaylandWindow::pointer_enter(void*, wl_pointer*, std::uint32_t,
                                  wl_surface*, wl_fixed_t, wl_fixed_t) {}

void WaylandWindow::pointer_leave(void*, wl_pointer*, std::uint32_t,
                                  wl_surface*) {}

void WaylandWindow::pointer_motion(void*, wl_pointer*, std::uint32_t,
                                   wl_fixed_t, wl_fixed_t) {}

void WaylandWindow::pointer_button(void*, wl_pointer*, std::uint32_t,
                                   std::uint32_t, std::uint32_t, std::uint32_t) {}

void WaylandWindow::pointer_axis(void* data, wl_pointer*, std::uint32_t,
                                 std::uint32_t axis, wl_fixed_t value) {
    auto* self = static_cast<WaylandWindow*>(data);
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL || value == 0 ||
        !self->key_handler_) {
        return;
    }
    self->key_handler_(value < 0 ? KeyAction::VolumeUp : KeyAction::VolumeDown);
}

void WaylandWindow::pointer_frame(void*, wl_pointer*) {}

void WaylandWindow::pointer_axis_source(void*, wl_pointer*, std::uint32_t) {}

void WaylandWindow::pointer_axis_stop(void*, wl_pointer*, std::uint32_t,
                                      std::uint32_t) {}

void WaylandWindow::pointer_axis_discrete(void*, wl_pointer*, std::uint32_t,
                                          std::int32_t) {}

void WaylandWindow::shm_format(void*, wl_shm*, std::uint32_t) {}

void WaylandWindow::osd_buffer_release(void* data, wl_buffer*) {
    static_cast<OsdBuffer*>(data)->busy = false;
}

void WaylandWindow::show_osd(const std::string& text) {
    if (osd_surface_ == nullptr || shm_ == nullptr) {
        log::warn("osd: no subsurface/shm");
        return;
    }

    OsdBuffer* target = nullptr;
    for (std::size_t offset = 0; offset < osd_buffers_.size(); ++offset) {
        OsdBuffer& candidate =
            osd_buffers_[(osd_next_ + offset) % osd_buffers_.size()];
        if (!candidate.busy) {
            target = &candidate;
            osd_next_ = (osd_next_ + offset + 1) % osd_buffers_.size();
            break;
        }
    }
    if (target == nullptr) {
        log::warn("osd: all buffers busy");
        return;
    }

    constexpr std::uint32_t kWidth = 1100;
    constexpr std::uint32_t kHeight = 700;
    const std::uint32_t stride = kWidth * 4;
    const std::size_t size = std::size_t(stride) * kHeight;

    if (target->buffer == nullptr) {
        const int fd = memfd_create("nrviewer-osd", MFD_CLOEXEC);
        if (fd < 0) {
            log::warn("osd: memfd_create failed: {}", std::strerror(errno));
            return;
        }
        if (ftruncate(fd, static_cast<off_t>(size)) != 0) {
            close(fd);
            return;
        }
        void* data = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (data == MAP_FAILED) {
            close(fd);
            return;
        }
        wl_shm_pool* pool = wl_shm_create_pool(shm_, fd, static_cast<int>(size));
        if (pool == nullptr) {
            munmap(data, size);
            close(fd);
            return;
        }
        wl_buffer* buffer = wl_shm_pool_create_buffer(
            pool, 0, static_cast<int>(kWidth), static_cast<int>(kHeight),
            static_cast<int>(stride), WL_SHM_FORMAT_ARGB8888);
        if (buffer == nullptr) {
            wl_shm_pool_destroy(pool);
            munmap(data, size);
            close(fd);
            return;
        }
        static constexpr wl_buffer_listener listener = {osd_buffer_release};
        wl_buffer_add_listener(buffer, &listener, target);
        target->buffer = buffer;
        target->pool = pool;
        target->fd = fd;
        target->data = data;
        target->size = size;
        target->stride = stride;
    }

    cairo_surface_t* surface = cairo_image_surface_create_for_data(
        static_cast<unsigned char*>(target->data), CAIRO_FORMAT_ARGB32,
        static_cast<int>(kWidth), static_cast<int>(kHeight),
        static_cast<int>(stride));
    cairo_t* context = cairo_create(surface);
    cairo_set_operator(context, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(context, 0, 0, 0, 0);
    cairo_paint(context);

    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t end = text.find('\n', start);
        lines.emplace_back(text.substr(start, end == std::string::npos
                                                ? std::string::npos
                                                : end - start));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    if (lines.empty()) lines.emplace_back();

    constexpr double kLineHeight = 27.0;
    const double content_height =
        std::min(double(kHeight), 24.0 + double(lines.size()) * kLineHeight + 16.0);

    cairo_set_operator(context, CAIRO_OPERATOR_OVER);
    cairo_set_source_rgba(context, 0.04, 0.05, 0.07, 0.86);
    cairo_rectangle(context, 0, 0, kWidth, content_height);
    cairo_fill(context);

    cairo_set_source_rgba(context, 0.30, 0.55, 0.90, 0.90);
    cairo_set_line_width(context, 2.0);
    cairo_rectangle(context, 1, 1, kWidth - 2, content_height - 2);
    cairo_stroke(context);

    cairo_select_font_face(context, "monospace", CAIRO_FONT_SLANT_NORMAL,
                           CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(context, 19.0);
    cairo_set_source_rgba(context, 0.94, 0.96, 1.0, 1.0);
    for (std::size_t index = 0; index < lines.size(); ++index) {
        if (24.0 + double(index) * kLineHeight > content_height - 12.0) break;
        cairo_move_to(context, 22.0, 34.0 + double(index) * kLineHeight);
        cairo_show_text(context, lines[index].c_str());
    }

    cairo_surface_flush(surface);
    cairo_destroy(context);
    cairo_surface_destroy(surface);

    target->busy = true;
    wl_surface_attach(osd_surface_, target->buffer, 0, 0);
    wl_surface_damage_buffer(osd_surface_, 0, 0,
                             static_cast<std::int32_t>(kWidth),
                             static_cast<std::int32_t>(kHeight));
    wl_surface_commit(osd_surface_);
    osd_visible_ = true;
    log::info("osd: show lines={} surface={}x{}", lines.size(),
              int(kWidth), int(kHeight));
}

void WaylandWindow::hide_osd() {
    if (osd_surface_ == nullptr || !osd_visible_) return;
    wl_surface_attach(osd_surface_, nullptr, 0, 0);
    wl_surface_commit(osd_surface_);
    osd_visible_ = false;
    log::info("osd: hide");
}

void WaylandWindow::keyboard_keymap(void*, wl_keyboard*, std::uint32_t, int fd,
                                    std::uint32_t) {
    if (fd >= 0) close(fd);
}

void WaylandWindow::keyboard_enter(void* data, wl_keyboard*, std::uint32_t,
                                   wl_surface*, wl_array*) {
    static_cast<WaylandWindow*>(data)->keys_down_.fill(false);
}

void WaylandWindow::keyboard_leave(void* data, wl_keyboard*, std::uint32_t,
                                   wl_surface*) {
    static_cast<WaylandWindow*>(data)->keys_down_.fill(false);
}

void WaylandWindow::keyboard_key(void* data, wl_keyboard*, std::uint32_t,
                                 std::uint32_t, std::uint32_t key,
                                 std::uint32_t state) {
    auto* self = static_cast<WaylandWindow*>(data);
    constexpr std::uint32_t kPressed = 1;
    if (key < self->keys_down_.size()) {
        if (state == 0) {
            self->keys_down_[key] = false;
            return;
        }
        // Wayland repeats pressed keys at the keyboard repeat rate. Act once
        // per physical press so G cycles one step instead of racing.
        if (self->keys_down_[key]) return;
        self->keys_down_[key] = true;
    } else if (state != kPressed) {
        return;
    }

    // Linux evdev keycodes.
    KeyAction action{};
    bool mapped = true;
    switch (key) {
        case 1:   // Escape
        case 16:  // q
            action = KeyAction::Quit;
            break;
        case 33:  // f
            action = KeyAction::Fullscreen;
            break;
        case 23:  // i
            action = KeyAction::ToggleInfo;
            break;
        case 34:  // g
            action = KeyAction::CycleMfg;
            break;
        case 10:  // 9
            action = KeyAction::VolumeDown;
            break;
        case 11:  // 0
            action = KeyAction::VolumeUp;
            break;
        case 50:  // m
            action = KeyAction::Mute;
            break;
        case 57:  // Space
            action = KeyAction::Pause;
            break;
        default:
            mapped = false;
            break;
    }
    if (!mapped) return;
    log::info("key: code={}", key);
    if (self->key_handler_) {
        self->key_handler_(action);
    } else if (action == KeyAction::Quit) {
        self->close_ = true;
    } else if (action == KeyAction::Fullscreen) {
        self->toggle_fullscreen();
    }
}

void WaylandWindow::keyboard_modifiers(void*, wl_keyboard*, std::uint32_t,
                                       std::uint32_t, std::uint32_t,
                                       std::uint32_t, std::uint32_t) {}

void WaylandWindow::keyboard_repeat(void*, wl_keyboard*, std::int32_t,
                                    std::int32_t) {}

void WaylandWindow::output_geometry(void* data, wl_output* wl_output,
                                    std::int32_t x, std::int32_t y,
                                    std::int32_t, std::int32_t, std::int32_t,
                                    const char*, const char*, std::int32_t) {
    auto* self = static_cast<WaylandWindow*>(data);
    for (Output& output : self->outputs_) {
        if (output.proxy == wl_output) {
            output.x = x;
            output.y = y;
            return;
        }
    }
}

void WaylandWindow::output_mode(void* data, wl_output* wl_output,
                                std::uint32_t flags, std::int32_t width,
                                std::int32_t height, std::int32_t) {
    auto* self = static_cast<WaylandWindow*>(data);
    constexpr std::uint32_t kCurrent = 0x1;
    if ((flags & kCurrent) == 0) return;
    for (Output& output : self->outputs_) {
        if (output.proxy == wl_output) {
            output.width = width;
            output.height = height;
            return;
        }
    }
}

void WaylandWindow::output_done(void*, wl_output*) {}

void WaylandWindow::output_scale(void*, wl_output*, std::int32_t) {}

void WaylandWindow::output_name(void* data, wl_output* output,
                                const char* name) {
    auto* self = static_cast<WaylandWindow*>(data);
    for (Output& candidate : self->outputs_) {
        if (candidate.proxy == output) {
            candidate.name = name;
            log::info("output: {} {}x{}", candidate.name, candidate.width,
                      candidate.height);
            if (!self->desired_output_name_.empty() &&
                candidate.name == self->desired_output_name_) {
                self->desired_output_ = output;
            }
            break;
        }
    }
}

void WaylandWindow::output_description(void*, wl_output*, const char*) {}

bool WaylandWindow::create(const std::string& output_name, bool fullscreen,
                           std::string& error) {
    desired_output_name_ = output_name;
    display_ = wl_display_connect(nullptr);
    if (display_ == nullptr) {
        error = "wl_display_connect failed; is WAYLAND_DISPLAY set?";
        return false;
    }

    registry_ = wl_display_get_registry(display_);
    static constexpr wl_registry_listener registry_listener = {
        registry_global, registry_global_remove,
    };
    wl_registry_add_listener(registry_, &registry_listener, this);
    if (wl_display_roundtrip(display_) < 0) {
        error = "wayland registry roundtrip failed";
        return false;
    }
    if (compositor_ == nullptr || wm_base_ == nullptr) {
        error = "compositor does not expose wl_compositor and xdg_wm_base";
        return false;
    }

    // A second roundtrip lets output names and keyboard capabilities arrive
    // before the toplevel is mapped fullscreen.
    wl_display_roundtrip(display_);

    surface_ = wl_compositor_create_surface(compositor_);
    if (surface_ == nullptr) {
        error = "wl_compositor.create_surface failed";
        return false;
    }
    if (subcompositor_ != nullptr && shm_ != nullptr) {
        osd_surface_ = wl_compositor_create_surface(compositor_);
        osd_subsurface_ =
            wl_subcompositor_get_subsurface(subcompositor_, osd_surface_, surface_);
        wl_subsurface_set_desync(osd_subsurface_);
        wl_subsurface_set_position(osd_subsurface_, 32, 32);
        wl_surface_set_buffer_scale(osd_surface_, 1);
        wl_region* empty = wl_compositor_create_region(compositor_);
        wl_surface_set_input_region(osd_surface_, empty);
        wl_region_destroy(empty);
        log::info("osd: subsurface ready");
    } else {
        log::warn("osd: wl_shm or wl_subcompositor unavailable");
    }
    xdg_surface_ = xdg_wm_base_get_xdg_surface(wm_base_, surface_);
    static constexpr xdg_surface_listener surface_listener = {surface_configure};
    xdg_surface_add_listener(xdg_surface_, &surface_listener, this);

    toplevel_ = xdg_surface_get_toplevel(xdg_surface_);
    static constexpr xdg_toplevel_listener toplevel_listener = {
        toplevel_configure, toplevel_close, toplevel_bounds, toplevel_capabilities,
    };
    xdg_toplevel_add_listener(toplevel_, &toplevel_listener, this);
    xdg_toplevel_set_title(toplevel_, "NRViewer");
    xdg_toplevel_set_app_id(toplevel_, "nrviewer");
    fullscreen_ = fullscreen;
    wl_surface_commit(surface_);
    flush();
    return true;
}

void WaylandWindow::poll_events(int timeout_ms) {
    if (display_ == nullptr) return;
    while (wl_display_prepare_read(display_) != 0) {
        if (wl_display_dispatch_pending(display_) < 0) {
            close_ = true;
            return;
        }
    }

    if (wl_display_flush(display_) < 0 && errno != EAGAIN) {
        wl_display_cancel_read(display_);
        close_ = true;
        return;
    }

    pollfd descriptor{wl_display_get_fd(display_), POLLIN, 0};
    const int result = poll(&descriptor, 1, timeout_ms);
    if (result > 0 && (descriptor.revents & POLLIN) != 0) {
        if (wl_display_read_events(display_) < 0) {
            if (errno != EAGAIN) close_ = true;
            return;
        }
        if (wl_display_dispatch_pending(display_) < 0) close_ = true;
    } else {
        wl_display_cancel_read(display_);
        if (result < 0 && errno != EINTR) close_ = true;
        if (result > 0 && (descriptor.revents & (POLLERR | POLLHUP)) != 0) {
            close_ = true;
        }
    }
}

void WaylandWindow::flush() {
    if (display_ != nullptr) wl_display_flush(display_);
}

void WaylandWindow::set_title(const std::string& title) {
    if (toplevel_ != nullptr) {
        xdg_toplevel_set_title(toplevel_, title.c_str());
        flush();
    }
}

void WaylandWindow::toggle_fullscreen() {
    if (toplevel_ == nullptr) return;
    fullscreen_ = !fullscreen_;
    if (fullscreen_) {
        xdg_toplevel_set_fullscreen(toplevel_, desired_output_);
    } else {
        xdg_toplevel_unset_fullscreen(toplevel_);
    }
    flush();
}

}  // namespace nrviewer
