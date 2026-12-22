// Private nested-compositor witness. capture-N.ppm is P6, RGB8, top-to-bottom;
// each pixel is three bytes in red, green, blue order (no alpha or padding).
// The caller must impose timeouts and reject placeholder or unexpected pixels.
#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"

namespace {
    using Json = nlohmann::json;

    struct Output {
        wl_output *object = nullptr;
        uint32_t global = 0;
        std::string name;
    };

    struct Constraints {
        uint32_t width = 0, height = 0;
        bool xrgb = false, argb = false;
    };

    struct Client {
        wl_display *display = nullptr;
        wl_registry *registry = nullptr;
        wl_shm *shm = nullptr;
        ext_output_image_capture_source_manager_v1 *source_manager = nullptr;
        ext_image_copy_capture_manager_v1 *capture_manager = nullptr;
        ext_image_capture_source_v1 *source = nullptr;
        ext_image_copy_capture_session_v1 *session = nullptr;
        std::vector<std::unique_ptr<Output>> outputs;
        Output *selected = nullptr;
        Constraints pending, constraints;
        bool constraints_ready = false, stopped = false, removed = false;
        bool frame_done = false, frame_failed = false, transformed = false;
        uint32_t failure_reason = 0, transform = 0;
    };

    void output_geometry(void *,
        wl_output *,
        int32_t,
        int32_t,
        int32_t,
        int32_t,
        int32_t,
        const char *,
        const char *,
        int32_t) {
    }
    void output_mode(void *, wl_output *, uint32_t, int32_t, int32_t, int32_t) {
    }
    void output_done(void *, wl_output *) {
    }
    void output_scale(void *, wl_output *, int32_t) {
    }
    void output_name(void *data, wl_output *, const char *name) {
        static_cast<Output *>(data)->name = name;
    }
    void output_description(void *, wl_output *, const char *) {
    }
    const wl_output_listener OUTPUT_LISTENER = {
        output_geometry, output_mode, output_done, output_scale, output_name, output_description};

    void global(
        void *data, wl_registry *registry, uint32_t name, const char *interface, uint32_t version) {
        auto &c = *static_cast<Client *>(data);
        if (std::strcmp(interface, wl_output_interface.name) == 0 && version >= 4) {
            auto output = std::make_unique<Output>();
            output->global = name;
            output->object =
                static_cast<wl_output *>(wl_registry_bind(registry, name, &wl_output_interface, 4));
            wl_output_add_listener(output->object, &OUTPUT_LISTENER, output.get());
            c.outputs.push_back(std::move(output));
        } else if (std::strcmp(interface, wl_shm_interface.name) == 0 && !c.shm) {
            c.shm = static_cast<wl_shm *>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
        } else if (std::strcmp(
                       interface, ext_output_image_capture_source_manager_v1_interface.name) == 0 &&
                   !c.source_manager) {
            c.source_manager =
                static_cast<ext_output_image_capture_source_manager_v1 *>(wl_registry_bind(
                    registry, name, &ext_output_image_capture_source_manager_v1_interface, 1));
        } else if (std::strcmp(interface, ext_image_copy_capture_manager_v1_interface.name) == 0 &&
                   !c.capture_manager) {
            c.capture_manager = static_cast<ext_image_copy_capture_manager_v1 *>(
                wl_registry_bind(registry, name, &ext_image_copy_capture_manager_v1_interface, 1));
        }
    }
    void global_remove(void *data, wl_registry *, uint32_t name) {
        auto &c = *static_cast<Client *>(data);
        for (auto &output : c.outputs) {
            if (output->global == name) {
                if (c.selected == output.get()) c.removed = true;
                output->name.clear();
            }
        }
    }
    const wl_registry_listener REGISTRY_LISTENER = {global, global_remove};

    void buffer_size(
        void *data, ext_image_copy_capture_session_v1 *, uint32_t width, uint32_t height) {
        auto &p = static_cast<Client *>(data)->pending;
        p.width = width;
        p.height = height;
    }
    void shm_format(void *data, ext_image_copy_capture_session_v1 *, uint32_t format) {
        auto &p = static_cast<Client *>(data)->pending;
        p.xrgb |= format == WL_SHM_FORMAT_XRGB8888;
        p.argb |= format == WL_SHM_FORMAT_ARGB8888;
    }
    void dmabuf_device(void *, ext_image_copy_capture_session_v1 *, wl_array *) {
    }
    void dmabuf_format(void *, ext_image_copy_capture_session_v1 *, uint32_t, wl_array *) {
    }
    void constraints_done(void *data, ext_image_copy_capture_session_v1 *) {
        auto &c = *static_cast<Client *>(data);
        c.constraints = c.pending;
        c.pending = {};
        c.constraints_ready = true;
    }
    void session_stopped(void *data, ext_image_copy_capture_session_v1 *) {
        static_cast<Client *>(data)->stopped = true;
    }
    const ext_image_copy_capture_session_v1_listener SESSION_LISTENER = {
        buffer_size, shm_format, dmabuf_device, dmabuf_format, constraints_done, session_stopped};

    void frame_transform(void *data, ext_image_copy_capture_frame_v1 *, uint32_t transform) {
        auto &c = *static_cast<Client *>(data);
        c.transform = transform;
        c.transformed = true;
    }
    void frame_damage(
        void *, ext_image_copy_capture_frame_v1 *, int32_t, int32_t, int32_t, int32_t) {
    }
    void frame_time(void *, ext_image_copy_capture_frame_v1 *, uint32_t, uint32_t, uint32_t) {
    }
    void frame_ready(void *data, ext_image_copy_capture_frame_v1 *) {
        static_cast<Client *>(data)->frame_done = true;
    }
    void frame_failed(void *data, ext_image_copy_capture_frame_v1 *, uint32_t reason) {
        auto &c = *static_cast<Client *>(data);
        c.frame_failed = true;
        c.failure_reason = reason;
        c.frame_done = true;
    }
    const ext_image_copy_capture_frame_v1_listener FRAME_LISTENER = {
        frame_transform, frame_damage, frame_time, frame_ready, frame_failed};

    void check(const Client &c) {
        if (c.stopped) throw std::runtime_error("capture session stopped or denied");
        if (c.removed) throw std::runtime_error("source output removed");
    }
    void roundtrip(Client const &c) {
        if (wl_display_roundtrip(c.display) < 0)
            throw std::runtime_error("Wayland roundtrip failed");
        check(c);
    }
    void dispatch(Client const &c) {
        if (wl_display_dispatch(c.display) < 0) throw std::runtime_error("Wayland dispatch failed");
        check(c);
    }

    struct Buffer {
        int fd = -1;
        void *data = MAP_FAILED;
        size_t size = 0;
        wl_buffer *object = nullptr;
        ~Buffer() {
            if (object) wl_buffer_destroy(object);
            if (data != MAP_FAILED) munmap(data, size);
            if (fd >= 0) close(fd);
        }
    };

    void capture(Client &c, const std::filesystem::path &directory, unsigned number) {
        check(c);
        if (!c.constraints_ready) throw std::runtime_error("capture constraints unavailable");
        const auto spec = c.constraints;
        constexpr uint32_t maxDimension = 8192;
        if (!spec.width || !spec.height || spec.width > maxDimension ||
            spec.height > maxDimension || (!spec.xrgb && !spec.argb))
            throw std::runtime_error("unsupported capture dimensions or shm format");
        const int32_t stride = static_cast<int32_t>(spec.width * 4);
        Buffer buffer;
        buffer.size = static_cast<size_t>(stride) * spec.height;
        buffer.fd = memfd_create("hyprimate-capture", MFD_CLOEXEC);
        if (buffer.fd < 0 || ftruncate(buffer.fd, static_cast<off_t>(buffer.size)) < 0)
            throw std::runtime_error("cannot allocate capture shm");
        buffer.data = mmap(nullptr, buffer.size, PROT_READ | PROT_WRITE, MAP_SHARED, buffer.fd, 0);
        if (buffer.data == MAP_FAILED) throw std::runtime_error("cannot map capture shm");
        auto *pool = wl_shm_create_pool(c.shm, buffer.fd, static_cast<int32_t>(buffer.size));
        if (!pool) throw std::runtime_error("cannot create shm pool");
        buffer.object = wl_shm_pool_create_buffer(pool,
            0,
            static_cast<int32_t>(spec.width),
            static_cast<int32_t>(spec.height),
            stride,
            spec.xrgb ? WL_SHM_FORMAT_XRGB8888 : WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
        if (!buffer.object) throw std::runtime_error("cannot create shm buffer");

        c.frame_done = c.frame_failed = c.transformed = false;
        auto *frame = ext_image_copy_capture_session_v1_create_frame(c.session);
        if (!frame) throw std::runtime_error("cannot create capture frame");
        ext_image_copy_capture_frame_v1_add_listener(frame, &FRAME_LISTENER, &c);
        ext_image_copy_capture_frame_v1_attach_buffer(frame, buffer.object);
        ext_image_copy_capture_frame_v1_damage_buffer(
            frame, 0, 0, static_cast<int32_t>(spec.width), static_cast<int32_t>(spec.height));
        ext_image_copy_capture_frame_v1_capture(frame);
        while (!c.frame_done) dispatch(c);
        if (c.frame_failed) {
            ext_image_copy_capture_frame_v1_destroy(frame);
            throw std::runtime_error("capture failed, reason " + std::to_string(c.failure_reason));
        }
        if (!c.transformed || c.transform != WL_OUTPUT_TRANSFORM_NORMAL) {
            ext_image_copy_capture_frame_v1_destroy(frame);
            throw std::runtime_error("capture has missing or non-normal transform");
        }
        const auto path = directory / ("capture-" + std::to_string(number) + ".ppm");
        std::ofstream file(path, std::ios::binary | std::ios::out | std::ios::trunc);
        if (!file) throw std::runtime_error("cannot create evidence file");
        file << "P6\n" << spec.width << ' ' << spec.height << "\n255\n";
        const auto *pixels = static_cast<const uint32_t *>(buffer.data);
        std::vector<char> row(static_cast<size_t>(spec.width) * 3);
        for (uint32_t y = 0; y < spec.height; ++y) {
            for (uint32_t x = 0; x < spec.width; ++x) {
                const uint32_t pixel = pixels[static_cast<size_t>(y) * spec.width + x];
                row[x * 3] = static_cast<char>((pixel >> 16) & 255);
                row[x * 3 + 1] = static_cast<char>((pixel >> 8) & 255);
                row[x * 3 + 2] = static_cast<char>(pixel & 255);
            }
            file.write(row.data(), static_cast<std::streamsize>(row.size()));
        }
        file.close();
        if (!file) throw std::runtime_error("cannot write evidence file");
        std::cout << Json{{"ready", path.string()},
                         {"width", spec.width},
                         {"height", spec.height},
                         {"format", "ppm-rgb8"}}
                         .dump()
                  << std::endl;
        ext_image_copy_capture_frame_v1_destroy(frame);
        roundtrip(c);
        std::cout << Json{{"parked", true}}.dump() << std::endl;
    }

    void run(const char *name, const char *directory_name) {
        const std::filesystem::path directory = std::filesystem::absolute(directory_name);
        if (!std::filesystem::create_directory(directory))
            throw std::runtime_error("evidence directory must be new");
        Client c;
        c.display = wl_display_connect(nullptr);
        if (!c.display) throw std::runtime_error("cannot connect to Wayland display");
        c.registry = wl_display_get_registry(c.display);
        wl_registry_add_listener(c.registry, &REGISTRY_LISTENER, &c);
        roundtrip(c);
        roundtrip(c);
        if (!c.shm || !c.source_manager || !c.capture_manager)
            throw std::runtime_error("required capture globals unavailable or denied");
        for (const auto &output : c.outputs) {
            if (output->name == name) {
                if (c.selected) throw std::runtime_error("duplicate source output name");
                c.selected = output.get();
            }
        }
        if (!c.selected) throw std::runtime_error("named source output not found");
        c.source = ext_output_image_capture_source_manager_v1_create_source(
            c.source_manager, c.selected->object);
        if (!c.source) throw std::runtime_error("cannot create capture source");
        c.session =
            ext_image_copy_capture_manager_v1_create_session(c.capture_manager, c.source, 0);
        if (!c.session) throw std::runtime_error("cannot create capture session");
        ext_image_copy_capture_session_v1_add_listener(c.session, &SESSION_LISTENER, &c);
        while (!c.constraints_ready) dispatch(c);

        std::string input;
        unsigned number = 0;
        bool quit = false;
        while (!quit) {
            if (wl_display_dispatch_pending(c.display) < 0 || wl_display_flush(c.display) < 0)
                throw std::runtime_error("Wayland connection failed");
            check(c);
            pollfd fds[] = {{STDIN_FILENO, POLLIN, 0}, {wl_display_get_fd(c.display), POLLIN, 0}};
            int result = poll(fds, 2, -1);
            while (result < 0 && errno == EINTR) result = poll(fds, 2, -1);
            if (result < 0) throw std::runtime_error("poll failed");
            if (fds[1].revents & (POLLIN | POLLERR | POLLHUP)) dispatch(c);
            if (fds[0].revents & (POLLIN | POLLHUP)) {
                char bytes[4096];
                ssize_t count = read(STDIN_FILENO, bytes, sizeof(bytes));
                while (count < 0 && errno == EINTR)
                    count = read(STDIN_FILENO, bytes, sizeof(bytes));
                if (count < 0) throw std::runtime_error("stdin read failed");
                if (count == 0) break;
                input.append(bytes, static_cast<size_t>(count));
                if (input.size() > 65536) throw std::runtime_error("stdin command too large");
                while (!quit) {
                    const auto end = input.find('\n');
                    if (end == std::string::npos) break;
                    auto const command = Json::parse(input.substr(0, end));
                    input.erase(0, end + 1);
                    if (command == Json{{"capture", true}})
                        capture(c, directory, ++number);
                    else if (command == Json{{"quit", true}})
                        quit = true;
                    else
                        throw std::runtime_error("invalid command");
                }
            }
            if (fds[0].revents & (POLLERR | POLLNVAL))
                throw std::runtime_error("stdin poll failed");
        }
        ext_image_copy_capture_session_v1_destroy(c.session);
        ext_image_capture_source_v1_destroy(c.source);
        ext_image_copy_capture_manager_v1_destroy(c.capture_manager);
        ext_output_image_capture_source_manager_v1_destroy(c.source_manager);
        for (auto &output : c.outputs) wl_output_release(output->object);
        wl_shm_destroy(c.shm);
        wl_registry_destroy(c.registry);
        wl_display_disconnect(c.display);
    }
}  // namespace

int main(int argc, char **argv) {
    if (argc != 3) {
        std::cerr
            << "usage: capture-hold-client <private-source-output-name> <new-evidence-directory>\n";
        return 2;
    }
    const std::span<char *const> args(argv, static_cast<std::size_t>(argc));
    try {
        run(args[1], args[2]);
    } catch (const std::exception &error) {
        std::cerr << "capture-hold-client: " << error.what() << '\n';
        return 1;
    }
}
