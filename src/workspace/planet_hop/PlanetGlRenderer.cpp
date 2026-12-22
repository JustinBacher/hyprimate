#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <numbers>
#include <utility>

#include "shared/ScopeExit.hpp"
#include "workspace/planet_hop/PlanetDepth.hpp"
#include "workspace/planet_hop/PlanetGlPrivate.hpp"
#include "workspace/planet_hop/PlanetGlRenderer.hpp"

namespace hyprimate::workspace {
    namespace {
        constexpr std::array<float, 16> IDENTITY{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        using detail::capture_mix;
    }  // namespace
    bool PlanetGlRenderer::prepare_depth(const std::string &path) {
        if (m_depth_prepared && path == m_depth_path) return m_depth_error.empty();
        try {
            std::string prepared_path = path;
            auto depth = path.empty()
                             ? std::expected<planet_hop::DepthImage, std::string>{std::in_place}
                             : planet_hop::read_depth_image(path);
            m_depth_path = std::move(prepared_path);
            m_depth_width = depth ? static_cast<int>(depth->width) : 0;
            m_depth_height = depth ? static_cast<int>(depth->height) : 0;
            m_depth_pixels = depth ? std::move(depth->pixels) : std::vector<unsigned char>{};
            m_depth_error = depth ? std::string{} : std::move(depth.error());
            m_depth_prepared = depth.has_value();
        } catch (const std::bad_alloc &) {
            m_depth_path.clear();
            m_depth_error.clear();
            m_depth_pixels.clear();
            m_depth_width = m_depth_height = 0;
            m_depth_prepared = false;
        }
        m_depth_dirty = true;
        return m_depth_prepared;
    }
    bool PlanetGlRenderer::valid_draw(
        const DrawContext &context, std::span<const PlanetNeighborTextures> neighbors) {
        const auto &textures = context.textures.get();
        const auto &frame = context.frame.get();
        const auto progressValue = context.progress;
        if (textures.width <= 0 || textures.height <= 0 || textures.output == 0 ||
            !std::isfinite(progressValue) || progressValue < 0 || progressValue > 1 ||
            !std::isfinite(frame.radius) || !std::isfinite(frame.aspect) || frame.radius <= 0 ||
            frame.aspect <= 0) {
            return false;
        }
        const auto valid = [&](const PlanetCaptureTextures &capture) {
            if (capture.composite == 0 || capture.wallpaper == 0 ||
                capture.composite == textures.output || capture.wallpaper == textures.output ||
                capture.previous_wallpaper == textures.output) {
                return false;
            }
            const auto layerValid = [&](const PlanetLayerTextures &layer) {
                return layer.image != textures.output && layer.backdrop != textures.output &&
                       layer.previous_image != textures.output &&
                       layer.previous_backdrop != textures.output;
            };
            if (!layerValid(capture.bottom) || !layerValid(capture.windows) ||
                !layerValid(capture.top)) {
                return false;
            }
            return std::ranges::all_of(
                capture.floating, [&](const auto &item) { return layerValid(item.layer); });
        };
        if (!valid(textures.source) || !valid(textures.destination)) {
            return false;
        }
        if (std::ranges::any_of(neighbors, [&](const auto &neighbor) {
                return neighbor.image == textures.output ||
                       neighbor.previous_image == textures.output;
            })) {
            return false;
        }
        return true;
    }
    void PlanetGlRenderer::draw_endpoint(const DrawContext &context) {
        const auto &textures = context.textures.get();
        const auto progressValue = context.progress;
        const auto &full_screen = context.full_screen.get();
        const auto &capture = progressValue == 0 ? textures.source : textures.destination;
        if (!textures.native_hud) {
            draw_quad({.primary = {.image = capture.composite, .backdrop = 0},
                .view_projection = IDENTITY,
                .model = full_screen,
                .opacity = 1,
                .rect = {0, 0, 1, 1},
                .force_opaque = true});
        } else {
            // Never blit a composite that may contain a baked shell. Restore
            // only the native desktop layers; the monitor pass replays HUD.
            draw_quad({.primary = {.image = capture.wallpaper},
                .view_projection = IDENTITY,
                .model = full_screen,
                .opacity = 1,
                .rect = {0, 0, 1, 1},
                .force_opaque = true});
            glEnable(GL_BLEND);
            glBlendEquation(GL_FUNC_ADD);
            glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            draw_quad(
                {.primary = {.image = capture.windows.image, .backdrop = capture.windows.backdrop},
                    .view_projection = IDENTITY,
                    .model = full_screen,
                    .opacity = 1});
            for (const auto &item : capture.floating) {
                auto model = IDENTITY;
                model[0] = 2 * item.rect[2];
                model[5] = 2 * item.rect[3];
                model[12] = (2 * item.rect[0]) + item.rect[2] - 1;
                model[13] =
                    (textures.top_first ? 1.F : -1.F) * ((2 * item.rect[1]) + item.rect[3] - 1);
                auto rect = item.cropped ? std::array<float, 4>{0, 0, 1, 1} : item.rect;
                if (!item.cropped && textures.top_first) {
                    rect[1] = 1 - rect[1] - rect[3];
                }
                draw_quad({.primary = {.image = item.layer.image, .backdrop = item.layer.backdrop},
                    .view_projection = IDENTITY,
                    .model = model,
                    .opacity = std::isfinite(item.opacity) ? std::clamp(item.opacity, 0.F, 1.F) : 0,
                    .rect = rect});
            }
        }
    }
    PlanetGlRenderer::PreviewSamplers::~PreviewSamplers() {
        if (image) {
            glBindSampler(0, regular);
        }
        if (previous) {
            glBindSampler(3, regular);
        }
    }
    PlanetGlRenderer::NeighborView PlanetGlRenderer::neighbor_view(const DrawContext &context) {
        const auto &textures = context.textures.get();
        const auto &frame = context.frame.get();
        const auto progressValue = context.progress;
        const auto &settings = context.settings.get();
        const auto &view_projection = context.view_projection.get();
        NeighborView result;
        result.radius = static_cast<float>(frame.radius) * settings.solar_background_scale;
        const double bound =
            result.radius + (settings.depth_enabled ? std::abs(settings.depth_strength) : 0);
        for (std::size_t axis = 0; axis < 3; ++axis) {
            for (std::size_t side = 0; side < 2; ++side) {
                const float sign = side == 0 ? -1.F : 1.F;
                auto &plane = result.planes[(axis * 2) + side];
                for (std::size_t column = 0; column < 4; ++column) {
                    plane[column] = view_projection[(column * 4) + 3] +
                                    (sign * view_projection[(column * 4) + axis]);
                }
                plane[4] = bound * std::hypot(plane[0], plane[1], plane[2]);
            }
        }
        result.w_radius =
            bound * std::hypot(view_projection[3], view_projection[7], view_projection[11]);
        const double scaleX =
            std::hypot(view_projection[0], view_projection[4], view_projection[8]) *
            static_cast<float>(textures.width);
        const double scaleY =
            std::hypot(view_projection[1], view_projection[5], view_projection[9]) *
            static_cast<float>(textures.height);
        result.pixel_scale = bound * std::max(scaleX, scaleY);
        result.envelope = static_cast<float>(std::clamp(frame.endpoint_envelope, 0., 1.));
        result.limit = settings.rotation_enabled && std::isfinite(settings.rotation_limit)
                           ? std::clamp(settings.rotation_limit, 0.F, .5F)
                           : 0.F;
        result.motion = .08F * static_cast<float>(std::sin(progressValue * std::numbers::pi));
        return result;
    }
    int PlanetGlRenderer::neighbor_quality(const DrawContext &context,
        const NeighborView &view,
        const PlanetNeighborTextures &neighbor) {
        const auto &textures = context.textures.get();
        const auto &settings = context.settings.get();
        const auto &view_projection = context.view_projection.get();
        if (neighbor.endpoint.identity == textures.source_identity ||
            neighbor.endpoint.identity == textures.destination_identity) {
            return -1;
        }
        const auto &center = neighbor.center;
        if (!std::isfinite(center.x) || !std::isfinite(center.y) || !std::isfinite(center.z)) {
            return -1;
        }
        if (std::ranges::any_of(view.planes, [&](const auto &plane) {
                return (plane[0] * center.x) + (plane[1] * center.y) + (plane[2] * center.z) +
                           plane[3] <
                       -plane[4];
            })) {
            return -1;
        }
        const double clipW = (view_projection[3] * center.x) + (view_projection[7] * center.y) +
                             (view_projection[11] * center.z) + view_projection[15];
        const double pixels = view.pixel_scale / std::max(clipW - view.w_radius, 0.000001);
        if (pixels < 2) {
            return -1;
        }
        if (pixels < 96) {
            return 0;
        }
        const int pixelQuality = pixels < 256 ? 1 : 2;
        return std::min(std::clamp(settings.quality, 0, 2), pixelQuality);
    }
    bool PlanetGlRenderer::draw_neighbor(const DrawContext &context,
        const NeighborView &view,
        const PlanetNeighborTextures &neighbor,
        int quality,
        PreviewSamplers &sampling) {
        if (!prepare_mesh(quality)) {
            return false;
        }
        const auto placementValue = neighbor.endpoint.placement;
        const float phase =
            (static_cast<float>((placementValue * 11400714819323198485ULL) >> 56U) / 255.F) - .5F;
        const float angle = view.limit * view.envelope * ((.3F * phase) + view.motion);
        const float cosine = std::cos(angle);
        const float sine = std::sin(angle);
        const std::array<float, 9> rotationValue{cosine, 0, -sine, 0, 1, 0, sine, 0, cosine};
        const float mix =
            std::isfinite(neighbor.live_mix) ? std::clamp(neighbor.live_mix, 0.F, 1.F) : 1.F;
        const auto tint = planet_hop::neighbor_tint(placementValue,
            mix,
            neighbor.shared_wallpaper || neighbor.image == 0,
            neighbor.previous_image == 0,
            view.envelope);
        if ((neighbor.image == 0 || (mix < 1 && neighbor.previous_image == 0)) &&
            !prepare_neutral()) {
            return false;
        }
        const GLuint imageValue = neighbor.image != 0 ? neighbor.image : m_neutral_texture;
        const GLuint previousImage =
            neighbor.previous_image != 0 ? neighbor.previous_image : m_neutral_texture;
        const GLuint previousValue = mix < 1 ? previousImage : 0;
        const bool imageMipped = neighbor.image != 0 && neighbor.image_mipped;
        const bool previousMipped =
            previousValue != 0 && neighbor.previous_image != 0 && neighbor.previous_mipped;
        if (sampling.image != imageMipped) {
            glBindSampler(0, imageMipped ? m_mip_sampler : m_sampler);
            sampling.image = imageMipped;
        }
        if (sampling.previous != previousMipped) {
            glBindSampler(3, previousMipped ? m_mip_sampler : m_sampler);
            sampling.previous = previousMipped;
        }
        const double ownerAspect =
            std::isfinite(neighbor.endpoint.monitor_width) &&
                    std::isfinite(neighbor.endpoint.monitor_height) &&
                    neighbor.endpoint.monitor_width > 0 && neighbor.endpoint.monitor_height > 0
                ? neighbor.endpoint.monitor_width / neighbor.endpoint.monitor_height
                : 0;
        draw_surface(context,
            {.capture = context.textures.get().source,
                .center = neighbor.center,
                .rotation = rotationValue,
                .envelope = 1,
                .layer = {.image = imageValue,
                    .backdrop = 0,
                    .previous_image = previousValue,
                    .previous_backdrop = 0,
                    .live_mix = mix},
                .kind = 0,
                .elevation = 0,
                .opacity = 1,
                .radius = view.radius,
                .quality = quality,
                .tint = tint,
                .aspect = static_cast<float>(ownerAspect)});
        return true;
    }
    bool PlanetGlRenderer::draw_neighbors(
        const DrawContext &context, std::span<const PlanetNeighborTextures> neighbors) {
        if (neighbors.empty() || !std::isfinite(context.settings.get().solar_background_scale) ||
            context.settings.get().solar_background_scale <= 0) {
            return true;
        }
        PreviewSamplers sampling{m_sampler};
        const NeighborView view = neighbor_view(context);
        for (const auto &neighbor : neighbors) {
            const int qualityValue = neighbor_quality(context, view, neighbor);
            if (qualityValue >= 0 &&
                !draw_neighbor(context, view, neighbor, qualityValue, sampling)) {
                return false;
            }
        }
        return prepare_mesh(context.settings.get().quality);
    }
    void PlanetGlRenderer::draw_floating(const DrawContext &context,
        const EndpointDraw &endpoint,
        const PlanetFloatingTextures &item) {
        const auto &textures = context.textures.get();
        const auto &frame = context.frame.get();
        const auto &settings = context.settings.get();
        const auto &view_projection = context.view_projection.get();
        const auto &center = endpoint.center;
        const auto &rotation = endpoint.rotation.get();
        const auto envelopeValue = endpoint.envelope;
        const float relief = settings.depth_enabled ? std::abs(settings.depth_strength) * 0.5F : 0;
        const double coordU = item.rect[0] + (item.rect[2] * 0.5);
        const double coordV = item.rect[1] + (item.rect[3] * 0.5);
        const auto frameValue = planet_hop::floating_window_frame({.u = coordU,
            .v = coordV,
            .aspect = frame.aspect,
            .radius = frame.radius,
            .coverage = frame.coverage,
            .curvature = envelopeValue,
            .rotation = rotation,
            .center = center,
            .elevation = relief + std::max(0.0F, settings.elevation)});
        if (!frameValue) {
            return;
        }
        const auto &anchor = frameValue->anchor;
        const auto &right = frameValue->right;
        const auto &up_axis = frameValue->up;
        auto model = IDENTITY;
        const float width = 2 * static_cast<float>(frame.aspect) * item.rect[2];
        const float height = 2 * item.rect[3];
        model[0] = static_cast<float>(right.x) * width;
        model[1] = static_cast<float>(right.y) * width;
        model[2] = static_cast<float>(right.z) * width;
        model[4] = static_cast<float>(up_axis.x) * height;
        model[5] = static_cast<float>(up_axis.y) * height;
        model[6] = static_cast<float>(up_axis.z) * height;
        model[12] = static_cast<float>(anchor.position.x);
        model[13] = static_cast<float>(anchor.position.y);
        model[14] = static_cast<float>(anchor.position.z);
        const bool previous = capture_mix(item.layer) < 1;
        const PlanetLayerTextures primaryValue =
            previous ? PlanetLayerTextures{.image = item.layer.previous_image,
                           .backdrop = item.layer.previous_backdrop}
                     : item.layer;
        const PlanetLayerTextures secondaryValue{
            .image = item.layer.image, .backdrop = item.layer.backdrop};
        draw_quad({.primary = primaryValue,
            .view_projection = view_projection,
            .model = model,
            .opacity = std::isfinite(item.opacity) ? std::clamp(item.opacity, 0.0F, 1.0F) : 0,
            .rect = item.cropped ? std::array<float, 4>{0, 0, 1, 1} : item.rect,
            .force_opaque = false,
            .secondary = secondaryValue,
            .mix = previous ? capture_mix(item.layer) : 0,
            .top_first = textures.top_first});
    }
    void PlanetGlRenderer::draw_layers(const DrawContext &context, const EndpointDraw &endpoint) {
        const auto &textures = context.textures.get();
        const auto &settings = context.settings.get();
        const auto &capture = endpoint.capture.get();
        const auto &center = endpoint.center;
        const auto &rotation = endpoint.rotation.get();
        const auto envelopeValue = endpoint.envelope;
        const auto sourceValue = endpoint.source;
        const float overlayOpacity =
            settings.overlay_mode == 2 ? fade_opacity(context, sourceValue) : 1;
        if (settings.overlay_mode != 1 && !textures.native_hud) {
            draw_surface(context,
                {.capture = capture,
                    .center = center,
                    .rotation = rotation,
                    .envelope = envelopeValue,
                    .layer = capture.bottom,
                    .kind = 2,
                    .elevation = 0.003F,
                    .opacity = overlayOpacity});
        }
        if (settings.window_mode != 1) {
            const float opacityValue =
                settings.window_mode == 2 ? fade_opacity(context, sourceValue) : 1;
            draw_surface(context,
                {.capture = capture,
                    .center = center,
                    .rotation = rotation,
                    .envelope = envelopeValue,
                    .layer = capture.windows,
                    .kind = 1,
                    .elevation = 0.006F,
                    .opacity = opacityValue});
        }
        for (const auto &item : capture.floating) {
            draw_floating(context, endpoint, item);
        }
        if (settings.overlay_mode != 1 && !textures.native_hud) {
            draw_surface(context,
                {.capture = capture,
                    .center = center,
                    .rotation = rotation,
                    .envelope = envelopeValue,
                    .layer = capture.top,
                    .kind = 2,
                    .elevation = std::max(0.0F, settings.elevation) + 0.01F,
                    .opacity = overlayOpacity});
        }
    }
    void PlanetGlRenderer::draw_hud(const DrawContext &context, bool top) {
        const auto &source =
            top ? context.textures.get().source.top : context.textures.get().source.bottom;
        const auto &destination = top ? context.textures.get().destination.top
                                      : context.textures.get().destination.bottom;
        glDisable(GL_DEPTH_TEST);
        draw_quad({.primary = source,
            .view_projection = IDENTITY,
            .model = context.full_screen,
            .opacity = 1,
            .rect = {0, 0, 1, 1},
            .force_opaque = false,
            .secondary = destination,
            .mix = static_cast<float>(context.progress)});
        glEnable(GL_DEPTH_TEST);
    }
    float PlanetGlRenderer::fade_opacity(const DrawContext &context, bool source) {
        const float width = std::isfinite(context.settings.get().fade)
                                ? std::clamp(context.settings.get().fade, 0.02F, 1.0F)
                                : 0.2F;
        const auto distance = static_cast<float>(source ? context.progress : 1 - context.progress);
        const float amount = std::clamp(distance / width, 0.0F, 1.0F);
        return 1.0F - (amount * amount * (3.0F - (2.0F * amount)));
    }
    bool PlanetGlRenderer::draw_raw(const PlanetFrameTextures &textures,
        const planet_hop::Frame &frame,
        double progress,
        const PlanetRenderSettings &settings,
        std::span<const PlanetNeighborTextures> neighbors) {
        std::array<float, 16> reflected_projection{};
        std::array<float, 16> reflected_inverse{};
        auto full_screen = IDENTITY;
        const DrawContext context{.textures = textures,
            .frame = frame,
            .progress = progress,
            .settings = settings,
            .view_projection = textures.top_first ? reflected_projection : frame.view_projection,
            .inverse_projection =
                textures.top_first ? reflected_inverse : frame.inverse_view_projection,
            .full_screen = full_screen};
        if (m_planet.id == 0 || !valid_draw(context, neighbors) || !bind_output(textures)) {
            return false;
        }
        GLint depth_function = 0;
        GLboolean depth_mask = GL_TRUE;
        GLfloat depth_clear = 1;
        glGetIntegerv(GL_DEPTH_FUNC, &depth_function);
        glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_mask);
        glGetFloatv(GL_DEPTH_CLEAR_VALUE, &depth_clear);
        const hyprimate::ScopeExit restoreDepthState{[&]() noexcept {
            glDepthFunc(static_cast<GLenum>(depth_function));
            glDepthMask(depth_mask);
            glClearDepthf(depth_clear);
        }};
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        full_screen[0] = full_screen[5] = 2;
        if (progress == 0 || progress == 1) {
            draw_endpoint(context);
            return true;
        }
        // Custom depth is optional: failed uploads retain pixels for retry and use
        // procedural depth, never the stale image from a previous setting.
        (void)upload_depth();
        if (!prepare_mesh(settings.quality)) {
            return false;
        }
        if (textures.top_first) {
            reflected_projection = frame.view_projection;
            reflected_inverse = frame.inverse_view_projection;
            for (std::size_t column = 0; column < 4; ++column) {
                reflected_projection[(column * 4) + 1] *= -1;
            }
            for (std::size_t row = 0; row < 4; ++row) {
                reflected_inverse[4 + row] *= -1;
            }
        }
        draw_sky(context);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LEQUAL);
        glDepthMask(GL_TRUE);
        glClearDepthf(1);
        glClear(GL_DEPTH_BUFFER_BIT);
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        if (!draw_neighbors(context, neighbors)) {
            return false;
        }
        draw_surface(context,
            {.capture = textures.source,
                .center = frame.source_center,
                .rotation = frame.source_rotation,
                .envelope = static_cast<float>(frame.source_curvature),
                .layer = {.image = textures.source.wallpaper,
                    .backdrop = 0,
                    .previous_image = textures.source.previous_wallpaper,
                    .previous_backdrop = 0,
                    .live_mix = textures.source.live_mix},
                .kind = 0,
                .elevation = 0,
                .opacity = 1});
        draw_surface(context,
            {.capture = textures.destination,
                .center = frame.destination_center,
                .rotation = frame.destination_rotation,
                .envelope = static_cast<float>(frame.destination_curvature),
                .layer = {.image = textures.destination.wallpaper,
                    .backdrop = 0,
                    .previous_image = textures.destination.previous_wallpaper,
                    .previous_backdrop = 0,
                    .live_mix = textures.destination.live_mix},
                .kind = 0,
                .elevation = 0,
                .opacity = 1});
        glDepthMask(GL_FALSE);
        if (settings.overlay_mode == 1 && !textures.native_hud) {
            draw_hud(context, false);
        }
        draw_layers(context,
            {.capture = textures.source,
                .center = frame.source_center,
                .rotation = frame.source_rotation,
                .envelope = static_cast<float>(frame.source_curvature),
                .source = true});
        draw_layers(context,
            {.capture = textures.destination,
                .center = frame.destination_center,
                .rotation = frame.destination_rotation,
                .envelope = static_cast<float>(frame.destination_curvature),
                .source = false});
        if (settings.overlay_mode == 1 && !textures.native_hud) {
            draw_hud(context, true);
        }
        // This marker labels the model phase used for this raster only; it is
        // neither a capture identity nor an output presentation receipt.
        if (std::getenv("HYPRIMATE_PLANET_PHASE_MARKER")) {
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_BLEND);
            glUseProgram(m_quad.id);
            const GLint enabled = glGetUniformLocation(m_quad.id, "planetPhaseMarker");
            const GLint phase = glGetUniformLocation(m_quad.id, "planetMarkerPhase");
            glUniform1i(enabled, 1);
            glUniform1f(phase, static_cast<float>(progress));
            GLfloat actual = 0;
            glGetUniformfv(m_quad.id, phase, &actual);
            std::fprintf(stderr,
                "[hyprimate] planet-evidence native-raster phase=%.9g requested=%.17g\n",
                static_cast<double>(actual),
                progress);
            draw_quad({.primary = {.image = textures.source.composite},
                .view_projection = IDENTITY,
                .model = full_screen,
                .opacity = 1});
            glUniform1i(enabled, 0);
        }
        return true;
    }
}  // namespace hyprimate::workspace
