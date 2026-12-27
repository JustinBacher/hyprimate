#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <vector>

#include "Check.hpp"
#include "workspace/WorkspaceInventoryPackage.hpp"

using namespace hyprimate::workspace;

namespace {
    using Texel = std::array<float, 4>;
    using Image = std::shared_ptr<int>;

    // Duck-typed frame mirroring the contract the builder accepts; no host types involved.
    struct Layer {
        JourneyEndpoint endpoint;
    };
    struct Preview {
        JourneyEndpoint endpoint;
        Image image;
        Image previous_image;
        double live_mix = 1;
    };
    struct Frame {
        Layer source;
        Layer destination;
        const std::vector<Preview> *neighbors = nullptr;
    };

    JourneyEndpoint endpoint(std::int64_t identity,
        std::optional<std::uint32_t> numbered,
        std::uint64_t owner,
        std::uint64_t placement,
        bool special = false) {
        JourneyEndpoint value;
        value.identity = identity;
        value.numbered = numbered;
        value.special = special;
        value.placement = placement;
        value.owner = owner;
        value.monitor_x = static_cast<double>(owner) * 100;
        value.monitor_y = 10;
        value.monitor_width = 1920;
        value.monitor_height = 1080;
        return value;
    }

    Image image(int texture) {
        return std::make_shared<int>(texture);
    }

    // Image handle value is the GL texture name; a zero handle is unusable.
    constexpr auto resolve = [](const Image &handle) -> GLuint {
        return handle ? static_cast<GLuint>(*handle) : 0U;
    };
    constexpr auto all = [](const JourneyEndpoint &) { return true; };

    bool build(WorkspaceInventoryBuild &out, const Frame &frame) {
        return WorkspaceInventoryBuilder::build(out, frame, all, resolve);
    }

    // Prepare-path duck types: the capture shape prepare_workspace_scene() reads. No host types.
    struct DesktopRect {
        double x = 0;
        double y = 0;
        double w = 1;
        double h = 1;
    };
    struct CaptureSurface {
        Image accumulated;
        Image backdrop;
    };
    struct PriorGeneration {
        CaptureSurface bottom;
        CaptureSurface windows;
        CaptureSurface top;
    };
    struct FloatingCapture {
        CaptureSurface layer;
        CaptureSurface previous_layer;
        double live_mix = 1;
        double opacity = 1;
        DesktopRect rect;
        bool cropped = false;
    };
    struct EndpointCapture {
        JourneyEndpoint endpoint;
        CaptureSurface bottom;
        CaptureSurface windows;
        CaptureSurface top;
        double live_mix = 1;
        std::shared_ptr<const PriorGeneration> previous;
        const std::vector<FloatingCapture> *floating = nullptr;
    };

    struct PrepareFrame {
        EndpointCapture source;
        EndpointCapture destination;
        const std::vector<Preview> *neighbors = nullptr;
        bool native_hud = false;
    };

    CaptureSurface make_surface(int base) {
        return CaptureSurface{image(base), image(base + 1)};
    }

    FloatingCapture make_window(int base, DesktopRect rect = DesktopRect{.25, .25, .25, .25}) {
        FloatingCapture window;
        window.layer = make_surface(base);
        window.rect = rect;
        return window;
    }

    // Bottom, window surface and top take textures base, base + 2 and base + 4.
    EndpointCapture make_endpoint_capture(
        const JourneyEndpoint &ep, int base, const std::vector<FloatingCapture> *floating) {
        EndpointCapture out;
        out.endpoint = ep;
        out.bottom = make_surface(base);
        out.windows = make_surface(base + 2);
        out.top = make_surface(base + 4);
        out.floating = floating;
        return out;
    }

    // Owns the vectors a PrepareFrame points into; never copy it after reset().
    // Source endpoint 1 and destination endpoint 2 share owner 7. Textures: source 10-15,
    // destination 20-25, source floating 40/41 and 50/51, destination floating 60/61, preview 3/4.
    struct PrepareFixture {
        std::vector<FloatingCapture> source_windows;
        std::vector<FloatingCapture> destination_windows;
        std::vector<Preview> neighbors;
        PrepareFrame frame;

        void reset() {
            source_windows = {make_window(40), make_window(50)};
            destination_windows = {make_window(60)};
            neighbors = {Preview{endpoint(3, 3, 7, 0), image(3), image(4), .5}};
            frame.source = make_endpoint_capture(endpoint(1, 1, 7, 0), 10, &source_windows);
            frame.destination =
                make_endpoint_capture(endpoint(2, 2, 7, 0), 20, &destination_windows);
            frame.neighbors = &neighbors;
            frame.native_hud = false;
        }
    };

    bool run(WorkspacePackageScene &storage, const PrepareFrame &frame, bool individual = false) {
        return prepare_workspace_scene(storage, frame, all, individual, resolve);
    }

    std::vector<std::array<float, 2>> side_and_kind(const WorkspacePackageScene &storage) {
        std::vector<std::array<float, 2>> out;
        for (const auto &item : storage.foreground) {
            out.push_back({item.state[0], item.state[3]});
        }
        return out;
    }

    std::vector<GLuint> first_textures(const WorkspacePackageScene &storage) {
        std::vector<GLuint> out;
        for (const auto &item : storage.foreground) {
            out.push_back(item.textures[0]);
        }
        return out;
    }

    // Rebuilds a 64-bit value from its four 16-bit chunks, asserting each chunk is an exact
    // integer in float range.
    std::uint64_t reassemble(const Texel &texel) {
        std::uint64_t value = 0;
        for (unsigned k = 0; k < 4; ++k) {
            CHECK(texel[k] >= 0.F && texel[k] <= 65535.F);
            CHECK(std::floor(texel[k]) == texel[k]);
            value |= static_cast<std::uint64_t>(texel[k]) << (16U * k);
        }
        return value;
    }

    void row_contents() {
        const auto source = endpoint(1, 1, 7, 0x0123456789ABCDEFULL);
        const auto destination = endpoint(2, 2, 7, 5);
        const std::vector<Preview> neighbors{{endpoint(3, 3, 9, 1), image(31), {}, .25}};
        const Frame frame{{source}, {destination}, &neighbors};
        WorkspaceInventoryBuild out;
        CHECK(build(out, frame));
        CHECK(out.texels.size() == 12);
        CHECK(out.previews.size() == 1);

        // Owner 7 holds rows 0 and 1, so its monitor index is 0 and count is 2.
        CHECK(out.texels[0] == (Texel{700.F, 10.F, 1920.F, 1080.F}));
        CHECK(out.texels[1] == (Texel{0.F, 2.F, 0.F, 1.F}));
        CHECK(out.texels[2] == (Texel{52719.F, 35243.F, 17767.F, 291.F}));
        CHECK(out.texels[3] == (Texel{1.F, 0.F, 0.F, 0.F}));

        CHECK(out.texels[4] == (Texel{700.F, 10.F, 1920.F, 1080.F}));
        CHECK(out.texels[5] == (Texel{1.F, 2.F, 0.F, 1.F}));
        CHECK(out.texels[7] == (Texel{2.F, 0.F, 0.F, 0.F}));

        // Owner 9 is the second monitor: index 1, count 1, numbered flag.
        CHECK(out.texels[8] == (Texel{900.F, 10.F, 1920.F, 1080.F}));
        CHECK(out.texels[9] == (Texel{0.F, 1.F, 1.F, 1.F}));
        CHECK(out.texels[11] == (Texel{3.F, 0.F, 0.F, 0.F}));

        // Preview item: row 2, live mix, opacity 1, kind 4, image slot only.
        const auto &item = out.previews.front();
        CHECK(item.state == (Texel{2.F, .25F, 1.F, 4.F}));
        CHECK(item.textures == (std::array<GLuint, 4>{31, 0, 0, 0}));
        CHECK(item.images == (Texel{1.F, 0.F, 0.F, 0.F}));
        CHECK(item.rect == (Texel{0.F, 0.F, 1.F, 1.F}));
        CHECK(item.image_rect == (Texel{0.F, 0.F, 1.F, 1.F}));
    }

    void ordering_and_draw_order() {
        // Within an owner the existing sort applies: non-special before special, numbered
        // before unnumbered, numbered ascending, then placement. Draw order is the frame's order.
        const auto source = endpoint(10, 5, 7, 1);
        const auto destination = endpoint(11, std::nullopt, 7, 3, true);
        const std::vector<Preview> neighbors{
            {endpoint(12, std::nullopt, 7, 0), image(12), {}, 1},
            {endpoint(13, 2, 7, 99), image(13), {}, 1},
            {endpoint(14, 9, 3, 0), image(14), {}, 1},
        };
        const Frame frame{{source}, {destination}, &neighbors};
        WorkspaceInventoryBuild out;
        CHECK(build(out, frame));
        CHECK(out.texels.size() == 20);

        // Owner 7 has four rows: numbered 2 (0), numbered 5 (1), unnumbered (2), special (3).
        CHECK(out.texels[1][0] == 1.F && out.texels[1][1] == 4.F && out.texels[1][2] == 1.F);
        CHECK(out.texels[5][0] == 3.F && out.texels[5][3] == 2.F);
        CHECK(out.texels[9][0] == 2.F && out.texels[9][3] == 0.F);
        CHECK(out.texels[13][0] == 0.F && out.texels[13][3] == 1.F);
        // Owner 3 sorts before owner 7 regardless of row order, so it is monitor 0.
        CHECK(out.texels[17][0] == 0.F && out.texels[17][1] == 1.F && out.texels[17][2] == 0.F);
        CHECK(out.texels[16][0] == 300.F);
        CHECK(out.texels[13][2] == 1.F);

        // Previews stay in frame order: rows 2, 3, 4 carry the named, numbered 2, owner-3 items.
        CHECK(out.previews.size() == 3);
        CHECK(out.previews[0].state[0] == 2.F);
        CHECK(out.previews[1].state[0] == 3.F);
        CHECK(out.previews[2].state[0] == 4.F);
        CHECK(out.previews[0].textures[0] == 12);
        CHECK(out.previews[1].textures[0] == 13);
        CHECK(out.previews[2].textures[0] == 14);
    }

    void exact_placement_chunks() {
        const std::vector<std::uint64_t> placements{0ULL,
            0x0123456789ABCDEFULL,
            0xFEDCBA9876543210ULL,
            std::numeric_limits<std::uint64_t>::max()};
        for (const auto placement : placements) {
            const auto source = endpoint(1, 1, 7, placement);
            const Frame frame{{source}, {endpoint(2, 2, 7, 0)}, nullptr};
            WorkspaceInventoryBuild out;
            CHECK(build(out, frame));
            CHECK(reassemble(out.texels[2]) == placement);
        }

        const auto source = endpoint(1, 1, 7, 0xFEDCBA9876543210ULL);
        const Frame frame{{source}, {endpoint(2, 2, 7, 0)}, nullptr};
        WorkspaceInventoryBuild out;
        CHECK(build(out, frame));
        CHECK(out.texels[2] == (Texel{12816.F, 30292.F, 47768.F, 65244.F}));

        const auto maximum = endpoint(1, 1, 7, std::numeric_limits<std::uint64_t>::max());
        const Frame top{{maximum}, {endpoint(2, 2, 7, 0)}, nullptr};
        CHECK(build(out, top));
        CHECK(out.texels[2] == (Texel{65535.F, 65535.F, 65535.F, 65535.F}));
    }

    void inclusion_and_items() {
        const auto source = endpoint(1, 1, 7, 0);
        const auto destination = endpoint(2, 2, 7, 0);
        const std::vector<Preview> neighbors{
            {endpoint(3, 3, 7, 0), image(3), image(4), .5},
            {endpoint(4, 4, 8, 0), image(5), {}, 1},
        };
        const Frame frame{{source}, {destination}, &neighbors};
        WorkspaceInventoryBuild out;
        const auto skip_owner_8 = [](const JourneyEndpoint &candidate) {
            return candidate.owner != 8;
        };
        CHECK(WorkspaceInventoryBuilder::build(out, frame, skip_owner_8, resolve));
        CHECK(out.texels.size() == 12);
        CHECK(out.previews.size() == 1);
        CHECK(out.previews[0].textures == (std::array<GLuint, 4>{3, 0, 4, 0}));
        CHECK(out.previews[0].images == (Texel{1.F, 0.F, 1.F, 0.F}));
        CHECK(out.previews[0].state == (Texel{2.F, .5F, 1.F, 4.F}));
    }

    void foreground_order() {
        PrepareFixture f;
        f.reset();
        WorkspacePackageScene storage;
        CHECK(run(storage, f.frame));
        const std::vector<std::array<float, 2>> full{
            {0, 0}, {0, 1}, {0, 2}, {0, 2}, {0, 3}, {1, 0}, {1, 1}, {1, 2}, {1, 3}};
        const std::vector<GLuint> full_textures{10, 12, 40, 50, 14, 20, 22, 60, 24};
        CHECK(side_and_kind(storage) == full);
        CHECK(first_textures(storage) == full_textures);
        CHECK(storage.inputs.foreground.size() == storage.foreground.size());
        CHECK(storage.inputs.foreground.data() == storage.foreground.data());
        CHECK(storage.previews.size() == 1);
        CHECK(storage.previews[0].mipmapped);

        f.frame.native_hud = true;
        CHECK(run(storage, f.frame));
        CHECK((side_and_kind(storage) ==
               std::vector<std::array<float, 2>>{{0, 1}, {0, 2}, {0, 2}, {1, 1}, {1, 2}}));
        CHECK((first_textures(storage) == std::vector<GLuint>{12, 40, 50, 22, 60}));

        f.frame.native_hud = false;
        CHECK(run(storage, f.frame, true));
        CHECK((
            side_and_kind(storage) == std::vector<std::array<float, 2>>{
                                          {0, 0}, {0, 2}, {0, 2}, {0, 3}, {1, 0}, {1, 2}, {1, 3}}));
        CHECK((first_textures(storage) == std::vector<GLuint>{10, 40, 50, 14, 20, 60, 24}));

        f.frame.native_hud = true;
        CHECK(run(storage, f.frame, true));
        CHECK(
            (side_and_kind(storage) == std::vector<std::array<float, 2>>{{0, 2}, {0, 2}, {1, 2}}));
        CHECK((first_textures(storage) == std::vector<GLuint>{40, 50, 60}));

        f.frame.native_hud = false;
        f.frame.neighbors = nullptr;
        CHECK(run(storage, f.frame));
        CHECK(side_and_kind(storage) == full);
        CHECK(storage.previews.empty());
        CHECK(storage.inventory.size() == 8);
    }

    void floating_window_fields() {
        PrepareFixture f;
        f.reset();
        auto cropped = make_window(40, {.25, .5, .125, .25});
        cropped.previous_layer = make_surface(42);
        cropped.live_mix = .25;
        cropped.opacity = .5;
        cropped.cropped = true;
        auto plain = make_window(44, {.5, .25, .125, .5});
        plain.opacity = .75;
        f.source_windows = {cropped, plain};
        f.destination_windows.clear();
        WorkspacePackageScene storage;
        CHECK(run(storage, f.frame));
        CHECK(storage.foreground.size() == 8);
        if (storage.foreground.size() < 4) {
            return;
        }
        const auto &a = storage.foreground[2];
        CHECK(a.state[3] == 2.F);
        CHECK(a.textures == (std::array<GLuint, 4>{40, 41, 42, 43}));
        CHECK(a.images == (std::array<float, 4>{1.F, 1.F, 1.F, 1.F}));
        CHECK(a.state == (std::array<float, 4>{0.F, .25F, .5F, 2.F}));
        CHECK(a.rect == (std::array<float, 4>{.25F, .5F, .125F, .25F}));
        CHECK(a.image_rect == (std::array<float, 4>{0.F, 0.F, 1.F, 1.F}));
        CHECK(!a.mipmapped);

        const auto &b = storage.foreground[3];
        CHECK(b.state[3] == 2.F);
        CHECK(b.textures == (std::array<GLuint, 4>{44, 45, 0, 0}));
        CHECK(b.images == (std::array<float, 4>{1.F, 1.F, 0.F, 0.F}));
        CHECK(b.state == (std::array<float, 4>{0.F, 1.F, .75F, 2.F}));
        CHECK(b.rect == (std::array<float, 4>{.5F, .25F, .125F, .5F}));
        CHECK(b.image_rect == b.rect);
        CHECK(!b.mipmapped);
    }

    void previous_generation_layers() {
        PrepareFixture f;
        f.reset();
        f.source_windows.clear();
        f.destination_windows.clear();
        auto prior = std::make_shared<PriorGeneration>();
        prior->bottom = make_surface(100);
        prior->windows = make_surface(102);
        prior->top = make_surface(104);
        f.frame.source.previous = prior;
        f.frame.source.live_mix = .5;
        f.frame.destination.live_mix = .75;
        WorkspacePackageScene storage;
        CHECK(run(storage, f.frame));
        CHECK((side_and_kind(storage) ==
               std::vector<std::array<float, 2>>{{0, 0}, {0, 1}, {0, 3}, {1, 0}, {1, 1}, {1, 3}}));
        CHECK(std::ranges::none_of(
            storage.foreground, [](const auto &item) { return item.mipmapped; }));
        CHECK(storage.foreground.size() == 6);
        if (storage.foreground.size() != 6) {
            return;
        }

        const auto &bottom = storage.foreground[0];
        CHECK(bottom.textures == (std::array<GLuint, 4>{10, 11, 100, 101}));
        CHECK(bottom.images == (std::array<float, 4>{1.F, 1.F, 1.F, 1.F}));
        CHECK(bottom.state == (std::array<float, 4>{0.F, .5F, 1.F, 0.F}));
        CHECK(bottom.rect == (std::array<float, 4>{0.F, 0.F, 1.F, 1.F}));
        CHECK(bottom.image_rect == (std::array<float, 4>{0.F, 0.F, 1.F, 1.F}));

        const auto &windows = storage.foreground[1];
        CHECK(windows.textures == (std::array<GLuint, 4>{12, 13, 102, 103}));
        CHECK(windows.state == (std::array<float, 4>{0.F, .5F, 1.F, 1.F}));

        const auto &top = storage.foreground[2];
        CHECK(top.textures == (std::array<GLuint, 4>{14, 15, 104, 105}));
        CHECK(top.state == (std::array<float, 4>{0.F, .5F, 1.F, 3.F}));

        const auto &other_bottom = storage.foreground[3];
        CHECK(other_bottom.textures == (std::array<GLuint, 4>{20, 21, 0, 0}));
        CHECK(other_bottom.images == (std::array<float, 4>{1.F, 1.F, 0.F, 0.F}));
        CHECK(other_bottom.state == (std::array<float, 4>{1.F, 1.F, 1.F, 0.F}));

        const auto &other_windows = storage.foreground[4];
        CHECK(other_windows.textures == (std::array<GLuint, 4>{22, 23, 0, 0}));
        CHECK(other_windows.state == (std::array<float, 4>{1.F, 1.F, 1.F, 1.F}));

        const auto &other_top = storage.foreground[5];
        CHECK(other_top.textures == (std::array<GLuint, 4>{24, 25, 0, 0}));
        CHECK(other_top.state == (std::array<float, 4>{1.F, 1.F, 1.F, 3.F}));
    }

    // Runs a frame that succeeds, mutates it into a decline, and requires that every span and
    // storage vector is empty afterwards.
    template <class Mutate>
    void expect_decline(Mutate mutate) {
        PrepareFixture f;
        f.reset();
        WorkspacePackageScene storage;
        CHECK(run(storage, f.frame));
        CHECK(
            !storage.inventory.empty() && !storage.previews.empty() && !storage.foreground.empty());
        mutate(f);
        CHECK(!run(storage, f.frame));
        CHECK(storage.inventory.empty() && storage.previews.empty() && storage.foreground.empty());
        CHECK(storage.inputs.inventory.empty() && storage.inputs.previews.empty() &&
              storage.inputs.foreground.empty());
    }

    void declines_leave_no_spans() {
        expect_decline([](PrepareFixture &f) { f.frame.source.bottom.accumulated.reset(); });
        expect_decline([](PrepareFixture &f) { f.frame.destination.top.backdrop = image(0); });
        expect_decline([](PrepareFixture &f) {
            auto prior = std::make_shared<PriorGeneration>();
            prior->bottom = make_surface(100);
            prior->windows = make_surface(102);
            prior->top = make_surface(104);
            prior->windows.backdrop.reset();
            f.frame.source.previous = prior;
        });
        expect_decline([](PrepareFixture &f) { f.source_windows[0].rect.w = 0; });
        expect_decline([](PrepareFixture &f) { f.destination_windows[0].rect.h = 0; });
        expect_decline(
            [](PrepareFixture &f) { f.source_windows[0].previous_layer.accumulated = image(0); });
        expect_decline([](PrepareFixture &f) { f.destination_windows[0].live_mix = .5; });
        expect_decline([](PrepareFixture &f) {
            f.source_windows[0].previous_layer = make_surface(70);
            f.source_windows[0].live_mix = 1.5;
        });
        expect_decline([](PrepareFixture &f) {
            f.source_windows[0].previous_layer = make_surface(70);
            f.source_windows[0].live_mix = -.5;
        });
        expect_decline([](PrepareFixture &f) { f.source_windows[1].opacity = 1.5; });
        expect_decline([](PrepareFixture &f) { f.frame.destination.endpoint.monitor_width = 0; });
        expect_decline([](PrepareFixture &f) { f.neighbors[0].live_mix = 2; });
        expect_decline([](PrepareFixture &f) { f.neighbors[0].image = image(0); });
    }

    void storage_is_reused() {
        PrepareFixture f;
        f.reset();
        WorkspacePackageScene storage;
        CHECK(run(storage, f.frame));
        auto inventory = storage.inventory.data();
        auto previews = storage.previews.data();
        auto foreground = storage.foreground.data();
        auto endpoints = storage.inventory_endpoints.data();
        auto order = storage.inventory_order.data();
        const auto inventory_count = storage.inputs.inventory.size();
        const auto foreground_count = storage.inputs.foreground.size();
        CHECK(inventory_count == 12);
        CHECK(storage.inputs.previews.size() == 1);
        CHECK(run(storage, f.frame));
        CHECK(storage.inventory.data() == inventory);
        CHECK(storage.previews.data() == previews);
        CHECK(storage.foreground.data() == foreground);
        CHECK(storage.inventory_endpoints.data() == endpoints);
        CHECK(storage.inventory_order.data() == order);
        CHECK(storage.inputs.inventory.data() == inventory);
        CHECK(storage.inputs.previews.data() == previews);
        CHECK(storage.inputs.foreground.data() == foreground);
        CHECK(storage.inputs.inventory.size() == inventory_count);
        CHECK(storage.inputs.foreground.size() == foreground_count);
    }

    void declines_unrepresentable() {
        WorkspaceInventoryBuild out;

        // Numbered workspaces are exact only up to 2^24.
        const Frame large{{endpoint(1, (1U << 24) + 1, 7, 0)}, {endpoint(2, 2, 7, 0)}, nullptr};
        CHECK(!build(out, large));
        CHECK(out.texels.empty() && out.previews.empty());
        const Frame boundary{{endpoint(1, 1U << 24, 7, 0)}, {endpoint(2, 2, 7, 0)}, nullptr};
        CHECK(build(out, boundary));

        // Non-positive or non-finite monitor geometry.
        auto zero_width = endpoint(1, 1, 7, 0);
        zero_width.monitor_width = 0;
        CHECK(!build(out, {{zero_width}, {endpoint(2, 2, 7, 0)}, nullptr}));
        auto infinite = endpoint(1, 1, 7, 0);
        infinite.monitor_height = std::numeric_limits<double>::infinity();
        CHECK(!build(out, {{infinite}, {endpoint(2, 2, 7, 0)}, nullptr}));

        // One owner must share one geometry snapshot.
        auto mismatched = endpoint(2, 2, 7, 0);
        mismatched.monitor_height = 1000;
        CHECK(!build(out, {{endpoint(1, 1, 7, 0)}, {mismatched}, nullptr}));

        // Row capacity: 4096 rows is the maximum, the next row is refused.
        std::vector<Preview> many;
        for (int i = 0; i < 4094; ++i) {
            many.push_back({endpoint(100 + i, std::nullopt, 7, static_cast<std::uint64_t>(i)),
                image(1),
                {},
                1});
        }
        CHECK(build(out, {{endpoint(1, 1, 7, 0)}, {endpoint(2, 2, 7, 0)}, &many}));
        CHECK(out.texels.size() == 4096 * 4);
        many.push_back({endpoint(9000, std::nullopt, 7, 9000), image(1), {}, 1});
        CHECK(!build(out, {{endpoint(1, 1, 7, 0)}, {endpoint(2, 2, 7, 0)}, &many}));
        CHECK(out.texels.empty());

        // Live mix must be finite and inside [0, 1].
        const std::vector<Preview> nan{{endpoint(3, 3, 7, 0), image(3), {}, std::nan("")}};
        CHECK(!build(out, {{endpoint(1, 1, 7, 0)}, {endpoint(2, 2, 7, 0)}, &nan}));
        const std::vector<Preview> over{{endpoint(3, 3, 7, 0), image(3), {}, 1.5}};
        CHECK(!build(out, {{endpoint(1, 1, 7, 0)}, {endpoint(2, 2, 7, 0)}, &over}));

        // A present image with an unusable texture declines instead of drawing without it.
        const std::vector<Preview> unusable{{endpoint(3, 3, 7, 0), image(0), {}, 1}};
        CHECK(!build(out, {{endpoint(1, 1, 7, 0)}, {endpoint(2, 2, 7, 0)}, &unusable}));
        CHECK(out.texels.empty() && out.previews.empty());
    }
}  // namespace

int main() {
    row_contents();
    ordering_and_draw_order();
    exact_placement_chunks();
    inclusion_and_items();
    declines_unrepresentable();
    foreground_order();
    floating_window_fields();
    previous_generation_layers();
    declines_leave_no_spans();
    storage_is_reused();
    return g_failures == 0 ? 0 : 1;
}
