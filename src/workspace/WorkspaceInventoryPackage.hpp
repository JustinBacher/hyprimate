#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <ranges>
#include <tuple>
#include <vector>

#include "shader/GlesRuntime.hpp"
#include "workspace/WorkspaceJourney.hpp"
#include "workspace/WorkspacePackageScene.hpp"

namespace hyprimate::workspace {
    // Host-neutral result of the generic `workspace.inventory` contract.
    //
    // texels: RGBA32F, four texels per row. Row 0 is the source, row 1 the destination, and
    //         rows 2.. the previews in the frame's draw order. Within a row:
    //         texel 0 = owner monitor x, y, width, height (logical px, y down);
    //         texel 1 = order on its monitor (0-based), listed workspaces on that monitor,
    //                   monitor index (0-based, ascending owner id), flags (1 numbered, 2 special);
    //         texel 2 = 64-bit placement as four 16-bit chunks, lowest first (exact in float);
    //         texel 3 = workspace number or 0, then reserved zeros.
    // previews: one shader item per preview row, kind 4, state.x = its inventory row, and
    //         mipmapped as Planet Hop draws them. Source and destination layers are not items
    //         here; prepare_workspace_scene() adds them.
    struct WorkspaceInventoryBuild {
        std::vector<std::array<float, 4>> texels;
        std::vector<shader::WorkspaceSceneItem> previews;
    };

    // Duck-typed frame: `source` and `destination` expose `.endpoint`, and `neighbors` is a
    // pointer or optional to a range of previews exposing `.endpoint`, `.image`,
    // `.previous_image`, and `.live_mix`. `included` selects which previews are listed, and
    // `texture` maps an opaque image handle to a GL texture, or 0 when unusable.
    //
    // build() declines (returns false and leaves `out` empty) when the inventory cannot be
    // represented exactly: too many rows, non-finite or non-positive monitor geometry, a
    // numbered workspace above 2^24, inconsistent geometry for one owner, an unusable image,
    // or a live mix outside [0, 1].
    struct WorkspaceInventoryBuilder {
        static constexpr std::size_t max_rows = 4096;
        static constexpr std::uint64_t max_numbered = 1ULL << 24;

        // One-shot build. Allocates its own scratch; per-frame callers use fill().
        template <class Frame, class Included, class TextureResolver>
        static bool build(WorkspaceInventoryBuild &out,
            const Frame &frame,
            const Included &included,
            const TextureResolver &texture) {
            std::vector<const JourneyEndpoint *> endpoints;
            std::vector<std::size_t> order;
            return fill(out.texels, out.previews, endpoints, order, frame, included, texture);
        }

        // build() into caller-owned vectors, with the same decline contract: `texels` and
        // `previews` are cleared on entry and again on decline. `endpoints` and `order` are
        // scratch. Capacity is reused, so repeated frames with the same row count do not
        // reallocate. `included` must be a pure predicate, since it runs twice per preview.
        template <class Frame, class Included, class TextureResolver>
        static bool fill(std::vector<std::array<float, 4>> &texels,
            std::vector<shader::WorkspaceSceneItem> &previews,
            std::vector<const JourneyEndpoint *> &endpoints,
            std::vector<std::size_t> &order,
            const Frame &frame,
            const Included &included,
            const TextureResolver &texture) {
            texels.clear();
            previews.clear();
            const auto decline = [&] {
                texels.clear();
                previews.clear();
                endpoints.clear();
                return false;
            };
            const auto &source = frame.source.endpoint;
            const auto &destination = frame.destination.endpoint;
            if (!representable(source) || !representable(destination)) {
                return decline();
            }
            endpoints.clear();
            endpoints.push_back(&source);
            endpoints.push_back(&destination);
            if (frame.neighbors) {
                for (const auto &preview : *frame.neighbors) {
                    if (!included(preview.endpoint)) {
                        continue;
                    }
                    if (endpoints.size() == max_rows || !representable(preview.endpoint) ||
                        !std::isfinite(preview.live_mix) || preview.live_mix < 0 ||
                        preview.live_mix > 1) {
                        return decline();
                    }
                    endpoints.push_back(&preview.endpoint);
                }
            }

            // Draw-order rows are fixed; order and count derive from the existing sort, grouped
            // by owner so each monitor's rows are contiguous.
            order.resize(endpoints.size());
            std::iota(order.begin(), order.end(), std::size_t{0});
            std::ranges::sort(order, std::ranges::less{}, [&](std::size_t row) {
                const auto &e = *endpoints[row];
                return std::tuple{e.owner, e.special, !e.numbered, e.numbered, e.placement, row};
            });

            texels.resize(endpoints.size() * 4);
            std::size_t monitor = 0;
            for (std::size_t begin = 0; begin < order.size();) {
                const auto &first = *endpoints[order[begin]];
                std::size_t end = begin + 1;
                while (end < order.size() && endpoints[order[end]]->owner == first.owner) {
                    ++end;
                }
                const auto count = static_cast<float>(end - begin);
                for (std::size_t k = begin; k < end; ++k) {
                    const auto row = order[k];
                    const auto &e = *endpoints[row];
                    if (!same_geometry(first, e)) {
                        return decline();
                    }
                    const auto base = row * 4;
                    texels[base] = {static_cast<float>(e.monitor_x),
                        static_cast<float>(e.monitor_y),
                        static_cast<float>(e.monitor_width),
                        static_cast<float>(e.monitor_height)};
                    texels[base + 1] = {static_cast<float>(k - begin),
                        count,
                        static_cast<float>(monitor),
                        (e.numbered ? 1.F : 0.F) + (e.special ? 2.F : 0.F)};
                    texels[base + 2] = {chunk(e.placement, 0),
                        chunk(e.placement, 16),
                        chunk(e.placement, 32),
                        chunk(e.placement, 48)};
                    texels[base + 3] = {static_cast<float>(e.numbered.value_or(0)), 0.F, 0.F, 0.F};
                }
                ++monitor;
                begin = end;
            }

            // Preview rows follow the source and destination rows in frame order. The same
            // predicate selects them again, so row 2 + i is the i-th listed preview.
            previews.reserve(endpoints.size() - 2);
            std::size_t row = 2;
            if (frame.neighbors) {
                for (const auto &preview : *frame.neighbors) {
                    if (!included(preview.endpoint)) {
                        continue;
                    }
                    shader::WorkspaceSceneItem item{};
                    item.textures[0] = texture(preview.image);
                    item.textures[2] = texture(preview.previous_image);
                    if ((preview.image && !item.textures[0]) ||
                        (preview.previous_image && !item.textures[2])) {
                        return decline();
                    }
                    item.state = {
                        static_cast<float>(row), static_cast<float>(preview.live_mix), 1.F, 4.F};
                    item.images = {
                        item.textures[0] ? 1.F : 0.F, 0.F, item.textures[2] ? 1.F : 0.F, 0.F};
                    item.mipmapped = true;
                    previews.push_back(item);
                    ++row;
                }
            }
            // Pointers into the frame are only valid during this call; capacity is kept.
            endpoints.clear();
            return true;
        }

      private:
        static bool representable(const JourneyEndpoint &e) {
            const auto width = static_cast<float>(e.monitor_width);
            const auto height = static_cast<float>(e.monitor_height);
            return (!e.numbered || *e.numbered <= max_numbered) &&
                   std::isfinite(static_cast<float>(e.monitor_x)) &&
                   std::isfinite(static_cast<float>(e.monitor_y)) && std::isfinite(width) &&
                   std::isfinite(height) && width > 0 && height > 0;
        }
        static bool same_geometry(const JourneyEndpoint &a, const JourneyEndpoint &b) {
            return a.monitor_x == b.monitor_x && a.monitor_y == b.monitor_y &&
                   a.monitor_width == b.monitor_width && a.monitor_height == b.monitor_height;
        }
        static float chunk(std::uint64_t placement, unsigned shift) {
            return static_cast<float>((placement >> shift) & 0xFFFFU);
        }
    };

    // Fills every scene input a package needs from one frame: the inventory texels and preview
    // items through WorkspaceInventoryBuilder::fill(), then the source and destination foreground
    // layers in that order. Each endpoint emits, in order: bottom (not with native_hud), the
    // window surface (not with individual_windows), its floating windows, and top (not with
    // native_hud). A layer whose image or backdrop texture is missing, a previous generation
    // without both of its textures, or a floating window with an invalid live mix, opacity or rect
    // declines the whole scene.
    //
    // Duck types: `frame.source` and `frame.destination` are captures exposing `.endpoint`,
    // `.bottom`, `.windows`, `.top`, `.live_mix`, `.floating` (pointer or optional to a range of
    // windows), and `.previous` (a smart pointer, read through `.get()`, to the
    // prior generation with `.bottom`, `.windows`, and `.top`). `frame.neighbors` and
    // `frame.native_hud` are as for the builder. Each window
    // exposes `.layer`, `.previous_layer`, `.live_mix`, `.opacity`, `.rect`, and `.cropped`.
    //
    // Items: state = {side (0 source, 1 destination), live mix, opacity, kind}. A layer's mix is
    // the capture's live mix when a previous generation exists, and 1 otherwise. Layers have
    // opacity 1. A floating window keeps its own live mix and opacity, and rect is its normalized
    // desktop rect. image_rect is the whole image when cropped, and rect otherwise. Fades,
    // overlay modes, transforms, elevation, tint and visibility are left to the package.
    //
    // Returns false when anything must be declined. Then every input span is empty and the
    // inventory, previews and foreground vectors are empty. On success the spans reference
    // storage vectors and stay valid until the next call.
    template <class Frame, class Included, class TextureResolver>
    bool prepare_workspace_scene(WorkspacePackageScene &storage,
        const Frame &frame,
        const Included &included,
        bool individual_windows,
        const TextureResolver &texture) {
        auto &inputs = storage.inputs;
        auto &foreground = storage.foreground;
        const auto decline = [&] {
            storage.inventory.clear();
            storage.previews.clear();
            foreground.clear();
            inputs.inventory = {};
            inputs.previews = {};
            inputs.foreground = {};
            return false;
        };
        if (!WorkspaceInventoryBuilder::fill(storage.inventory,
                storage.previews,
                storage.inventory_endpoints,
                storage.inventory_order,
                frame,
                included,
                texture)) {
            return decline();
        }
        foreground.clear();

        const auto presence = [](const std::array<GLuint, 4> &textures) {
            return std::array<float, 4>{textures[0] ? 1.F : 0.F,
                textures[1] ? 1.F : 0.F,
                textures[2] ? 1.F : 0.F,
                textures[3] ? 1.F : 0.F};
        };
        // Kind: 0 bottom, 1 window surface, 3 top. Textures: image, backdrop, previous image,
        // previous backdrop. A previous generation must supply both of its textures.
        const auto layer =
            [&](const auto &current, const auto *old, int kind, float side, float mix) {
                shader::WorkspaceSceneItem item{};
                item.textures = {texture(current.accumulated),
                    texture(current.backdrop),
                    old ? texture(old->accumulated) : 0,
                    old ? texture(old->backdrop) : 0};
                if (!item.textures[0] || !item.textures[1] ||
                    (old && (!item.textures[2] || !item.textures[3]))) {
                    return false;
                }
                item.images = presence(item.textures);
                item.state = {side, mix, 1.F, static_cast<float>(kind)};
                foreground.push_back(item);
                return true;
            };
        // Kind 2. Rect is the window's normalized desktop rect; image_rect samples the whole
        // image when the window is cropped, and its rect otherwise.
        const auto floating = [&](const auto &window, float side) {
            shader::WorkspaceSceneItem item{};
            item.textures = {texture(window.layer.accumulated),
                texture(window.layer.backdrop),
                texture(window.previous_layer.accumulated),
                texture(window.previous_layer.backdrop)};
            if (!item.textures[0] || !item.textures[1] ||
                (window.previous_layer.accumulated && !item.textures[2]) ||
                (window.previous_layer.backdrop && !item.textures[3]) ||
                ((item.textures[2] == 0) != (item.textures[3] == 0)) ||
                !std::isfinite(window.live_mix) || window.live_mix < 0 || window.live_mix > 1 ||
                (window.live_mix < 1 && !item.textures[2]) || !std::isfinite(window.opacity) ||
                window.opacity < 0 || window.opacity > 1 || !std::isfinite(window.rect.x) ||
                !std::isfinite(window.rect.y) || !std::isfinite(window.rect.w) ||
                !std::isfinite(window.rect.h) || window.rect.w <= 0 || window.rect.h <= 0) {
                return false;
            }
            item.images = presence(item.textures);
            item.rect = {static_cast<float>(window.rect.x),
                static_cast<float>(window.rect.y),
                static_cast<float>(window.rect.w),
                static_cast<float>(window.rect.h)};
            item.image_rect = window.cropped ? std::array<float, 4>{0.F, 0.F, 1.F, 1.F} : item.rect;
            item.state = {
                side, static_cast<float>(window.live_mix), static_cast<float>(window.opacity), 2.F};
            foreground.push_back(item);
            return true;
        };
        const auto endpoint = [&](const auto &capture, float side) {
            const auto *old = capture.previous.get();
            const float mix = old ? static_cast<float>(capture.live_mix) : 1.F;
            if (!frame.native_hud &&
                !layer(capture.bottom, old ? &old->bottom : nullptr, 0, side, mix)) {
                return false;
            }
            if (!individual_windows &&
                !layer(capture.windows, old ? &old->windows : nullptr, 1, side, mix)) {
                return false;
            }
            if (capture.floating) {
                for (const auto &window : *capture.floating) {
                    if (!floating(window, side)) {
                        return false;
                    }
                }
            }
            return frame.native_hud || layer(capture.top, old ? &old->top : nullptr, 3, side, mix);
        };
        if (!endpoint(frame.source, 0.F) || !endpoint(frame.destination, 1.F)) {
            return decline();
        }
        inputs.inventory = storage.inventory;
        inputs.previews = storage.previews;
        inputs.foreground = foreground;
        return true;
    }
}  // namespace hyprimate::workspace
