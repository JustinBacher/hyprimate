#include <functional>
#include <string>
#include <utility>

#include "Check.hpp"
#include "window/WindowCloseDraw.hpp"

using namespace hyprimate;
using namespace hyprimate::animation;

namespace {
    using Result = WindowCloseDraw::Result;
    constexpr Box SOURCE{0, 0, 100, 80};
    constexpr Handle HANDLE{};

    struct Scenario {
        WindowAnimationCore core;
        CallbackLifetime lifetime;
        WindowCloseDraw::Facts facts{SOURCE, 1, 7, 123, true, false};
        PassKind pass = PassKind::Live;
        bool capture = false;
        bool blur = false;
        bool receipt_valid = true;
        bool revoked = false;
        std::function<void()> in_receipt;
        std::function<void()> in_revocation;
        std::string order;

        explicit Scenario(bool bridge = true, bool public_only = true) {
            if (!bridge) facts.bridge_serial = 0;
            core.admit(WindowAnimationCore::Record{.ORIGIN = 1,
                .monitor = 1,
                .workspace = 2,
                .last_frame = 7,
                .source_device = SOURCE,
                .current = {.running = true,
                    .bounds = SOURCE,
                    .owner_pending = bridge,
                    .close_bridge_serial = facts.bridge_serial},
                .identity_handle = HANDLE,
                .phase =
                    WindowAnimationCore::DyingOwnedPhase{
                        .state = {.close = {.public_close_only = public_only},
                            .FADEOUT = 42,
                            .fadeout_info = {.fadeout = 42, .native_box = SOURCE, .scale = 1}},
                        .captured_alpha = 1},
                .window_lifecycle = true});
        }
        ~Scenario() {
            retire();
        }
        WindowCloseDraw attempt() {
            return {core, HANDLE, lifetime.ticket()};
        }
        void retire() {
            core.retire(HANDLE, End::Interrupted, false, [](const auto &, End) {});
        }
        bool validate(std::uint64_t fadeout, const CloseBridgeReceipt &receipt) {
            order += 'r';
            CHECK(fadeout == 42);
            CHECK(receipt.serial == 123 && receipt.frame == 7);
            if (in_receipt) in_receipt();
            return receipt_valid;
        }
        bool check_revocation(WindowAnimationCore::Record &) {
            order += 'v';
            if (in_revocation) in_revocation();
            return revoked;
        }
        Result admit(WindowCloseDraw &attempt) {
            const auto passKind = [&] {
                order += 'p';
                return pass;
            };
            const auto captures = [&] {
                order += 'c';
                return capture;
            };
            const auto blurMask = [&] {
                order += 'b';
                return blur;
            };
            const auto receipt = [&](auto fadeout, const auto &bridge) {
                return validate(fadeout, bridge);
            };
            const auto revocation = [&](auto &entry) { return check_revocation(entry); };
            return attempt.admit(facts, {passKind, captures, blurMask}, {receipt, revocation});
        }
        Result settle(WindowCloseDraw &attempt, bool drawn) {
            const auto receipt = [&](auto fadeout, const auto &bridge) {
                return validate(fadeout, bridge);
            };
            const auto revocation = [&](auto &entry) { return check_revocation(entry); };
            return attempt.settle(drawn, {receipt, revocation});
        }
    };
}  // namespace

int main() {
    {
        Scenario scene;
        auto draw = scene.attempt();
        CHECK(scene.admit(draw) == Result::Allow);
        CHECK(draw.real_pass() && draw.has_bridge());
        CHECK(scene.order == "pcbrpcv");
        CHECK(scene.settle(draw, true) == Result::Allow);
        CHECK(scene.order == "pcbrpcvrv");
        scene.revoked = true;
        CHECK(scene.settle(draw, true) == Result::InterruptPublic);
    }
    {
        Scenario stale;
        stale.facts.bridge_serial++;
        auto draw = stale.attempt();
        CHECK(stale.admit(draw) == Result::Refuse);
        CHECK(stale.order.empty());
    }
    {
        Scenario capture;
        capture.capture = true;
        auto draw = capture.attempt();
        CHECK(capture.admit(draw) == Result::Refuse);
        CHECK(capture.order == "pc");
    }
    {
        Scenario blur;
        blur.blur = true;
        auto draw = blur.attempt();
        CHECK(blur.admit(draw) == Result::Refuse);
        CHECK(blur.order == "pcb");
    }
    {
        Scenario changed_source;
        changed_source.facts.source.x++;
        auto draw = changed_source.attempt();
        CHECK(changed_source.admit(draw) == Result::InterruptPublic);
        CHECK(changed_source.order == "pcb");
    }
    {
        Scenario bad_receipt;
        bad_receipt.receipt_valid = false;
        auto draw = bad_receipt.attempt();
        CHECK(bad_receipt.admit(draw) == Result::InterruptPublic);
        CHECK(bad_receipt.order == "pcbr");
    }
    {
        Scenario replaced_receipt;
        replaced_receipt.in_receipt = [&] { ++replaced_receipt.core.record(HANDLE)->last_frame; };
        auto draw = replaced_receipt.attempt();
        CHECK(replaced_receipt.admit(draw) == Result::Refuse);
        CHECK(replaced_receipt.order == "pcbr");
    }
    {
        Scenario retired;
        retired.in_receipt = [&] { retired.retire(); };
        retired.receipt_valid = false;
        auto draw = retired.attempt();
        CHECK(retired.admit(draw) == Result::Refuse);
        CHECK(retired.order == "pcbr");
    }
    {
        Scenario invalidated;
        auto draw = invalidated.attempt();
        CHECK(invalidated.admit(draw) == Result::Allow);
        invalidated.in_receipt = [&] { invalidated.lifetime.invalidate(); };
        CHECK(invalidated.settle(draw, true) == Result::Refuse);
        CHECK(invalidated.order == "pcbrpcvr");
    }
    {
        Scenario retired(false);
        auto draw = retired.attempt();
        CHECK(retired.admit(draw) == Result::Allow);
        retired.in_revocation = [&] { retired.retire(); };
        retired.revoked = true;
        CHECK(retired.settle(draw, true) == Result::Refuse);
        CHECK(retired.order == "pcvv");
    }
    {
        Scenario replay(false);
        replay.pass = PassKind::WorkspaceSource;
        replay.revoked = true;
        auto draw = replay.attempt();
        CHECK(replay.admit(draw) == Result::Refuse);
        CHECK(replay.order == "pv");
    }
    {
        Scenario captured(false, false);
        auto draw = captured.attempt();
        CHECK(captured.admit(draw) == Result::Allow);
        CHECK(captured.settle(draw, false) == Result::EndInterrupted);
        CHECK(captured.order == "p");
    }
}
