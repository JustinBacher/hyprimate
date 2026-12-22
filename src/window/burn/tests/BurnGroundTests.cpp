#include <algorithm>
#include <chrono>
#include <cmath>
#include <span>
#include <type_traits>
#include <utility>

#include "Check.hpp"
#include "window/burn/BurnGround.hpp"

using namespace hyprimate;
using namespace hyprimate::animation;
using Particle = CBurnGround::Particle;
static_assert(std::is_same_v<
    std::ranges::range_reference_t<decltype(std::declval<const CBurnGround &>().areas())>,
    const CBurnGround::Area &>);
namespace {
    const Box SCREEN{0, 0, 960, 640};
    ScreenFacts screen(double seconds, MonitorId monitor = 1, WorkspaceId workspace = 11) {
        return {.monitor = monitor,
            .now = Clock::time_point{} + std::chrono::duration_cast<Clock::duration>(
                                             std::chrono::duration<double>(seconds)),
            .screen = monitor == 1 ? SCREEN : Box{960, 0, 960, 640},
            .scale = 1,
            .enabled = true,
            .workspace = workspace};
    }
    Step step() {
        return {.elapsed = .016,
            .capture = {400, 400, 100, 100},
            .screen = SCREEN,
            .movement_enabled = true,
            .monitor = 1,
            .workspace = 11};
    }
    const CBurnGround::Area &area(
        const CBurnGround &ground, MonitorId monitor = 1, WorkspaceId workspace = 11) {
        auto areas = ground.areas();
        const auto found = std::ranges::find_if(areas, [&](const auto &item) {
            return item.monitor == monitor && item.workspace == workspace;
        });
        CHECK(found != areas.end());
        return *found;
    }
    const CBurnGround::Cell &cell(const CBurnGround::Area &area, Vec2 point) {
        const auto column = static_cast<std::size_t>(
            (point.x - area.screen.x) / area.screen.w * CBurnGround::WIDTH);
        const auto row = static_cast<std::size_t>(
            (point.y - area.screen.y) / area.screen.h * CBurnGround::HEIGHT);
        return area.cells[row * CBurnGround::WIDTH + column];
    }
    float total(const CBurnGround::Area &area) {
        float result = 0;
        for (const auto &cell : area.cells) result += cell.damage();
        return result;
    }
    void move(CBurnGround &ground,
        Box from,
        Box to,
        const BurnParams &params,
        std::uint64_t seed,
        WindowId window = 0,
        double sample_seconds = .016) {
        auto frame = step();
        frame.elapsed = 0;  // A real movement sample can acquire style on this frame.
        frame.window = window;
        frame.capture = to;
        frame.motion = Motion{.from_capture = from,
            .capture = to,
            .translated = from.x != to.x || from.y != to.y,
            .resized = from.w != to.w || from.h != to.h,
            .sample_seconds = sample_seconds};
        ground.stamp({to, 1, false, seed}, params, frame, false);
    }
    std::span<const Particle> particles(const CBurnGround::Area &field) {
        return {field.particles.data(), field.particle_count};
    }
    const Particle *find_particle(const CBurnGround::Area &field, const Particle &sample) {
        const auto live = particles(field);
        const auto found = std::ranges::find_if(live, [&](const Particle &p) {
            return p.owner == sample.owner && p.kind == sample.kind &&
                   p.source.x == sample.source.x && p.source.y == sample.source.y &&
                   p.shape == sample.shape;
        });
        return found == live.end() ? nullptr : &*found;
    }
    BurnParams debris_settings() {
        BurnParams result;
        result.fragment_density = 2;
        result.ember_density = 1;
        result.smoke_density = 1;
        result.wind_strength = 0;
        return result;
    }
}  // namespace
int main() {
    const BurnParams params;
    {
        CBurnGround ground;
        const auto first = step();
        ground.stamp({first.capture, .5, false, 1}, params, first);
        auto second = first;
        second.monitor = 2;
        second.workspace = 22;
        second.screen.x += 960;
        second.capture.x += 960;
        ground.stamp({second.capture, .5, false, 2}, params, second);
        auto areas = ground.areas();
        auto it = areas.begin();
        CHECK(it != areas.end() && (*it).monitor == 1 && (*it).workspace == 11 && (*it).active());
        if (it != areas.end()) ++it;
        CHECK(it != areas.end() && (*it).monitor == 2 && (*it).workspace == 22 && (*it).active());
        if (it != areas.end()) ++it;
        CHECK(it == areas.end());

        ground.clear(1);
        auto remaining = ground.areas();
        auto only = remaining.begin();
        CHECK(only != remaining.end() && (*only).monitor == 2);
        if (only != remaining.end()) ++only;
        CHECK(only == remaining.end());
    }
    {
        CBurnGround ground;
        ground.tick(screen(0));
        auto motion = step();
        motion.motion = Motion{
            .from_capture = {100, 100, 100, 100}, .capture = motion.capture, .translated = true};
        motion.motion->workspace_shifted = true;
        ground.stamp({motion.capture, 1, false, 17}, params, motion, false);
        CHECK(!ground.active(1));  // Switching desktops did not burn a path across them.
        motion.motion->workspace_shifted = false;
        ground.stamp({motion.capture, 1, false, 17}, params, motion, false);
        const auto &field = area(ground);
        CHECK(cell(field, {255, 255}).movement_damage() > 0);
        CHECK(cell(field, {105, 455}).movement_damage() == 0);  // Outside the diagonal sweep.
        CHECK(cell(field, {455, 455}).movement_damage() == 0);  // Still under the moving window.
        CHECK(total(field) == 0);  // Movement never writes the closing scorch.
        CHECK(field.opening_count == 0);  // A pure move is never an opening.
        CHECK(field.particle_count > 0);
        CHECK(field.particle_count <= CBurnGround::MAX_PARTICLES);
        ground.tick(screen(0));
        const float initialHeat = cell(field, {255, 255}).movement_heat();
        ground.tick(screen(.5, 1, 12));  // A hidden workspace ages without being discarded.
        CHECK(cell(field, {255, 255}).movement_heat() < initialHeat);
        CHECK(cell(field, {255, 255}).movement_damage() > 0);
        ground.cancel(17);  // Interruption leaves deposited movement history.
        CHECK(cell(field, {255, 255}).movement_damage() > 0);
        ground.tick(screen(1.5));
        CHECK(cell(field, {255, 255}).movement_damage() > 0);
        ground.tick(screen(3.3));
        CHECK(!ground.active(
            1));  // Includes the last erase transition: tick must observe before/after.
    }
    {
        CBurnGround ground;
        ground.tick(screen(0));
        const BurnParams debris = debris_settings();
        const Box from{100.5, 70, 180, 400}, to{101, 70, 180, 400};
        move(ground, from, to, debris, 71);
        const auto &field = area(ground);
        const float initial = cell(field, {105, 215}).movement_damage();
        CHECK(initial > 0);  // A subpixel exposure need not reach the cell center.
        CHECK(initial < .5);  // Nor should half a pixel get a full-strength char.
        CHECK(!particles(field).empty());
        const std::size_t countValue = field.particle_count;
        ground.tick(screen(.05));
        const float cooled = cell(field, {105, 215}).movement_heat();
        for (int index = 0; index < 64; ++index) move(ground, from, to, debris, 71);
        CHECK(field.particle_count == countValue);
        CHECK(cell(field, {105, 215}).movement_heat() == cooled);
        CHECK(cell(field, {105, 215}).movement_damage() == initial);

        move(ground, to, {110, 70, 180, 400}, debris, 71);
        CHECK(cell(field, {105, 215}).movement_damage() > initial);
        CHECK(cell(field, {165, 215}).movement_damage() == 0);
        CHECK(field.particle_count <= CBurnGround::MAX_PARTICLES);
    }
    {
        CBurnGround ground;
        // This stream starts with a zero draw, so the first eligible strip sheds paper.
        CHECK(ground.initialize_stream(0x61C8864680B583EBULL));
        ground.tick(screen(0));
        move(ground, {170, 100, 160, 350}, {260, 100, 160, 350}, debris_settings(), 73);
        const auto live = particles(area(ground));
        CHECK(!live.empty());
        if (!live.empty()) {
            CHECK(live.front().kind == Particle::Kind::Paper);
            // Shipped WASI uses the direction sample before the angular speed sample.
            CHECK(std::abs(live.front().spin - 4.1197529582747565) < 1e-12);
        }
    }
    {
        // Paper sources lie in the wallpaper revealed by the trailing edge, not
        // in the current client box. With no wind they fly away from that edge.
        const BurnParams debris = debris_settings();
        for (const bool rightValue : {true, false}) {
            CBurnGround ground;
            ground.tick(screen(0));
            const Box fromValue{rightValue ? 170. : 260., 100, 160, 350};
            const Box toValue{rightValue ? 260. : 170., 100, 160, 350};
            move(ground, fromValue, toValue, debris, 73);
            const auto &field = area(ground);
            const auto liveValue = particles(field);
            const auto paper = std::ranges::find(liveValue, Particle::Kind::Paper, &Particle::kind);
            CHECK(paper != liveValue.end());
            CHECK(std::ranges::count(liveValue, Particle::Kind::Smoke, &Particle::kind) > 0);
            CHECK(std::ranges::count(liveValue, Particle::Kind::Ember, &Particle::kind) > 0);
            CHECK(std::ranges::count(liveValue, Particle::Kind::Paper, &Particle::kind) >
                  std::ranges::count(liveValue, Particle::Kind::Smoke, &Particle::kind));
            for (const auto &p : liveValue) {
                CHECK(p.source.x >= (rightValue ? 170 : 330));
                CHECK(p.source.x <= (rightValue ? 260 : 420));
                CHECK(p.source.y >= 100 && p.source.y <= 450);
                CHECK(p.size > 0 && p.age == 0 && p.lifetime > .3);
                CHECK(p.fold >= -1 && p.fold <= 1);
                CHECK(p.char_depth >= 0 && p.char_depth <= 1);
                CHECK(p.shape >= 0 && p.shape <= 1);
            }
            if (paper == liveValue.end()) continue;
            const Particle initialValue = *paper;
            ground.tick(screen(.3));  // A stopped window's last clinging fragments still peel.
            const auto *in_flight = find_particle(field, initialValue);
            CHECK(in_flight && (rightValue ? in_flight->position.x < initialValue.position.x
                                           : in_flight->position.x > initialValue.position.x));
            CHECK(in_flight && in_flight->angle != initialValue.angle);
            ground.tick(screen(4));
            CHECK(!ground.active(1));
        }
    }
    {
        // Identical fresh strips inherit different signed velocity from the
        // observation interval, even though all three acquire at elapsed=0.
        const BurnParams debris = debris_settings();
        for (const bool rightValue2 : {true, false}) {
            CBurnGround slow, fast, subdivided;
            const Box fromValue2{rightValue2 ? 180. : 204., 60, 180, 400};
            const Box toValue2{rightValue2 ? 204. : 180., 60, 180, 400};
            slow.tick(screen(0));
            fast.tick(screen(0));
            subdivided.tick(screen(0));
            move(slow, fromValue2, toValue2, debris, 81, 0, .18);
            move(fast, fromValue2, toValue2, debris, 81, 0, .01);
            move(subdivided, fromValue2, toValue2, debris, 81, 0, .01);
            const auto slowValue = particles(area(slow));
            const auto paper = std::ranges::find(slowValue, Particle::Kind::Paper, &Particle::kind);
            CHECK(paper != slowValue.end());
            if (paper == slowValue.end()) continue;
            const auto *faster = find_particle(area(fast), *paper);
            CHECK(faster && (rightValue2 ? faster->velocity.x > paper->velocity.x
                                         : faster->velocity.x < paper->velocity.x));

            // Drag and flutter integrate consistently across partial ticks,
            // including a tick that crosses the last attachment instant.
            fast.tick(screen(.3));
            for (int i = 1; i <= 15; ++i) subdivided.tick(screen(i * .02));
            const auto *single = find_particle(area(fast), *paper);
            const auto *split = find_particle(area(subdivided), *paper);
            CHECK(single && split);
            if (single && split) {
                CHECK(std::abs(single->position.x - split->position.x) < .00001);
                CHECK(std::abs(single->position.y - split->position.y) < .00001);
                CHECK(std::abs(single->angle - split->angle) < .00001);
                CHECK(std::abs(single->fold - split->fold) < .00001);
            }
        }
    }
    {
        // Observe a clinging flake by its edge-following motion, not by an
        // implementation flag. Its source stays fixed through reversal/cancel.
        CBurnGround ground;
        ground.tick(screen(0));
        const BurnParams debris = debris_settings();
        const Box upperValue{160, 30, 150, 275}, lowerValue{160, 335, 150, 275};
        const auto translated = [](Box box, double distance) {
            box.x += distance;
            return box;
        };
        move(ground, upperValue, translated(upperValue, 45), debris, 201, 74);
        move(ground, lowerValue, translated(lowerValue, 45), debris, 202, 75);
        const auto &field = area(ground);
        const auto before = field.particles;
        const auto countBefore = field.particle_count;
        move(ground, translated(upperValue, 45), translated(upperValue, 49), debris, 203, 74);
        move(ground, translated(lowerValue, 45), translated(lowerValue, 49), debris, 204, 75);
        const auto following = [&](std::uint64_t owner) -> const Particle * {
            for (std::size_t i = 0; i < countBefore; ++i) {
                const auto &sample = before[i];
                if (sample.owner != owner || sample.kind != Particle::Kind::Paper) continue;
                const auto *p = find_particle(field, sample);
                if (p && p->position.x > sample.position.x + 3.99) return p;
            }
            return nullptr;
        };
        const auto *upper = following(74);
        const auto *lower = following(75);
        CHECK(upper && lower);
        if (upper && lower) {
            const Particle attached = *upper, lowerPaper = *lower;
            ground.tick(screen(.01));
            move(ground,
                translated(upperValue, 49),
                translated(upperValue, 129),
                debris,
                205,
                74,
                .01);
            const auto *fast = find_particle(field, attached);
            CHECK(fast && std::abs(fast->position.x - attached.position.x - 80) < .001);
            if (!fast) return 1;
            const Particle upperPaper = *fast;
            move(ground, translated(upperValue, 129), translated(upperValue, 123), debris, 206, 74);
            ground.cancel(75);  // A coincident acquisition seed is not the live window ID.
            ground.tick(screen(.03));
            const auto *reversed = find_particle(field, upperPaper);
            CHECK(reversed && reversed->position.x < upperPaper.position.x);
            const auto *still_held = find_particle(field, lowerPaper);
            CHECK(still_held && still_held->position.x == lowerPaper.position.x);
            auto hidden = step();
            hidden.window = 75;
            hidden.workspace_visible = false;
            ground.stamp({hidden.capture, 1, false, 206}, debris, hidden, false);
            ground.tick(screen(.06));
            const auto *cancelled = find_particle(field, lowerPaper);
            CHECK(cancelled && cancelled->position.x < lowerPaper.position.x);
        }
        ground.clear(1);
        CHECK(!ground.active(1));
    }
    {
        // Movement's local healing and reheating don't touch a closing scorch
        // at the same world position.
        CBurnGround ground;
        ground.tick(screen(0));
        auto closing = step();
        closing.movement_enabled = false;
        closing.dying = true;
        ground.stamp({{100, 100, 180, 180}, 0, true, 76}, params, closing);
        const auto &field = area(ground);
        const Vec2 testPoint{165, 165};
        const float closed = cell(field, testPoint).damage();
        CHECK(closed > 0);
        CHECK(cell(field, testPoint).movement_damage() == 0);

        auto debris = debris_settings();
        debris.scorch_lifetime = .06;
        debris.healing_duration = .16;
        const Box fromValue3{120, 120, 180, 160}, toValue3{210, 120, 180, 160};
        move(ground, fromValue3, toValue3, debris, 77);
        const float burned = cell(field, testPoint).movement_damage();
        CHECK(burned > .8);
        CHECK(cell(field, testPoint).damage() == closed);
        ground.tick(screen(.04));
        const float cooling = cell(field, testPoint).movement_heat();
        move(ground, fromValue3, toValue3, debris, 77);
        CHECK(cell(field, testPoint).movement_heat() == cooling);
        ground.tick(screen(.148));  // About 55% through healing, not yet a fresh field.
        const float healingValue = cell(field, testPoint).movement_damage();
        CHECK(healingValue > 0 && healingValue < burned);
        const float healingHeat = cell(field, testPoint).movement_heat();
        move(ground, toValue3, fromValue3, debris, 77);
        move(ground, fromValue3, toValue3, debris, 77);
        CHECK(cell(field, testPoint).movement_damage() > healingValue);
        CHECK(cell(field, testPoint).movement_heat() > healingHeat);
        CHECK(std::ranges::any_of(particles(field), [](const Particle &p) {
            return p.kind == Particle::Kind::Paper && p.age == 0 && p.source.x < 210;
        }));
        ground.tick(screen(.4));
        CHECK(cell(field, testPoint).movement_damage() == 0);
        CHECK(cell(field, testPoint).movement_heat() == 0);
        CHECK(cell(field, testPoint).damage() == closed);
        const float closingHeat = cell(field, testPoint).heat();
        move(ground, fromValue3, toValue3, debris, 77);
        CHECK(cell(field, testPoint).movement_damage() == burned);
        CHECK(cell(field, testPoint).movement_heat() > 0);
        CHECK(cell(field, testPoint).heat() == closingHeat);
        CHECK(std::ranges::any_of(particles(field),
            [](const Particle &p) { return p.kind == Particle::Kind::Paper && p.age == 0; }));
    }
    {
        // growth heats nothing; shrink exposes strips. Both work without debris.
        CBurnGround ground;
        ground.tick(screen(0));
        auto no_debris = params;
        no_debris.fragment_density = no_debris.ember_density = no_debris.smoke_density = 0;
        const Box small{190, 190, 100, 100}, large{170, 170, 140, 140};
        move(ground, small, large, no_debris, 78);
        const auto &lip = area(ground);
        CHECK(cell(lip, {155, 225}).movement_heat() == 0);
        CHECK(cell(lip, {325, 225}).movement_heat() == 0);
        CHECK(cell(lip, {225, 155}).movement_heat() == 0);
        CHECK(cell(lip, {225, 325}).movement_heat() == 0);
        CHECK(cell(lip, {135, 225}).movement_damage() == 0);
        CHECK(cell(lip, {175, 225}).movement_damage() == 0);
        CHECK(particles(lip).empty());
        ground.tick(screen(.3));
        CHECK(!ground.active(1));
        move(ground, large, small, no_debris, 78);
        const auto &field = area(ground);
        CHECK(cell(field, {175, 225}).movement_damage() > 0);
        CHECK(cell(field, {305, 225}).movement_damage() > 0);
        CHECK(cell(field, {225, 175}).movement_damage() > 0);
        CHECK(cell(field, {225, 305}).movement_damage() > 0);
        CHECK(cell(field, {225, 225}).movement_damage() == 0);
        CHECK(particles(field).empty());
    }
    {
        // Swept bounds and sources are screen-logical across outputs. Filling
        // the particle pool must not stop subsequent wallpaper deposition.
        CBurnGround ground;
        ground.tick(screen(0));
        ground.tick(screen(0, 2, 22));
        const BurnParams debris = debris_settings();
        for (int i = 0; i < 27; ++i) {
            const double xValue = 40 * static_cast<double>(i);
            move(ground, {xValue, 100, 180, 300}, {xValue + 40, 100, 180, 300}, debris, 79);
        }
        const auto &first = area(ground);
        const auto &second = area(ground, 2, 22);
        CHECK(first.particle_count == CBurnGround::MAX_PARTICLES);
        CHECK(cell(first, {905, 205}).movement_damage() > .8);
        CHECK(cell(second, {1035, 205}).movement_damage() > .8);
        CHECK(cell(second, {1155, 205}).movement_damage() == 0);
        CHECK(!particles(second).empty());
        for (const auto &p : particles(second)) {
            CHECK(p.source.x >= 960 && p.source.x <= 1080);
        }
        auto changed_output = screen(0, 2, 22);
        changed_output.screen.x += 100;
        ground.tick(changed_output);
        CHECK(!ground.active(2));
        CHECK(ground.active(1));
    }
    {
        CBurnGround ground;
        auto opening = step();
        opening.movement_enabled = false;
        ground.stamp({{100, 100, 300, 300}, .45, false, 27}, params, opening);
        CHECK(area(ground).opening_count == 1);
        CHECK(total(area(ground)) ==
              0);  // Exact output-resolution front, never rasterized into coarse cells.
        CHECK(area(ground).openings[0].front.progress == .45);
        ground.cancel(27);
        CHECK(area(ground).opening_count == 0);
        CHECK(ground.active(1));  // Erasing a transient rim still requests one final damaged frame.
        ground.tick(screen(0));
        CHECK(!ground.active(1));
    }
    {
        CBurnGround ground;
        ground.tick(screen(0));
        auto closing = step();
        closing.movement_enabled = false;
        closing.dying = true;
        const Box captureValue{100, 100, 400, 400};
        ground.stamp({captureValue, .6, true, 31}, params, closing);
        ground.tick(screen(0));
        CHECK(cell(area(ground), {105, 105}).damage() > 0);
        CHECK(cell(area(ground), {295, 295}).damage() == 0);
        ground.tick(screen(.4));
        const double edgeAge = cell(area(ground), {105, 105}).age;
        ground.stamp({captureValue, 0, true, 31}, params, closing);
        CHECK(cell(area(ground), {295, 295}).damage() > 0);
        CHECK(cell(area(ground), {105, 105}).age ==
              edgeAge);  // The advancing front never reheats old rim.
        const float finalScorch = total(area(ground));
        ground.cancel(31);
        CHECK(total(area(ground)) == finalScorch);
        ground.tick(screen(4));
        CHECK(!ground.active(1));
    }
    {
        CBurnGround ground;
        ground.tick(screen(0));
        ground.tick(screen(0, 2, 22));
        auto closing = step();
        closing.movement_enabled = false;
        closing.dying = true;
        ground.stamp({{900, 100, 160, 300}, 0, true, 41}, params, closing);
        CHECK(total(area(ground, 1, 11)) > 0);
        CHECK(total(area(ground, 2, 22)) >
              0);  // Same front interval replicated to each overlapping output.
        CHECK(!ground.active(3));
        ground.clear(2);
        ground.tick(screen(0, 2, 22));
        CHECK(!ground.active(2));
        CHECK(ground.active(1));
    }
    {
        CBurnGround ground;
        auto hidden = step();
        hidden.workspace_visible = false;
        ground.stamp({hidden.capture, 0, true, 51}, params, hidden);
        CHECK(!ground.active(1));
        hidden.workspace_visible = true;
        hidden.workspace_moving = true;
        ground.stamp({hidden.capture, 0, true, 51}, params, hidden);
        CHECK(!ground.active(1));
        hidden.workspace_moving = false;
        hidden.stalled = true;
        ground.stamp({hidden.capture, 0, true, 51}, params, hidden);
        CHECK(!ground.active(1));
    }
    {
        // Two separated scorches heal independently through the shared dirty
        // bounds: the short region must disappear (and leave the bounds)
        // while the long region survives, replaying the same stamps/ticks
        // must reproduce exact per-cell damage and bounds, and a later write
        // into the healed region must become visible again.
        CBurnGround first, second;
        BurnParams short_params = params;
        short_params.scorch_lifetime = .05;
        short_params.healing_duration = .1;
        short_params.variation = 0;  // Arrival is the plain radius: every in-box cell burns.
        BurnParams long_params = params;
        long_params.scorch_lifetime = 30;
        long_params.healing_duration = 30;
        long_params.variation = 0;
        auto closing = step();
        closing.movement_enabled = false;
        closing.dying = true;
        const auto scorch = [](CBurnGround &ground,
                                const auto &stamp_step,
                                Box capture,
                                const BurnParams &burn_params,
                                std::uint64_t seed) {
            ground.stamp({capture, 1, true, seed}, burn_params, stamp_step);
            ground.stamp({capture, 0, true, seed}, burn_params, stamp_step);
        };
        const auto stampRegions = [&] {
            first.tick(screen(0));
            second.tick(screen(0));
            scorch(first, closing, {100, 100, 200, 200}, short_params, 61);
            scorch(first, closing, {600, 400, 200, 200}, long_params, 62);
            scorch(second, closing, {100, 100, 200, 200}, short_params, 61);
            scorch(second, closing, {600, 400, 200, 200}, long_params, 62);
        };
        const auto exactlyEqual = [&] {
            const auto &left = area(first);
            const auto &right = area(second);
            CHECK(left.cell_left == right.cell_left && left.cell_top == right.cell_top &&
                  left.cell_right == right.cell_right && left.cell_bottom == right.cell_bottom);
            CHECK(left.particle_count == right.particle_count);
            for (std::size_t index = 0; index < left.cells.size(); ++index) {
                CHECK(left.cells[index].damage() == right.cells[index].damage());
                CHECK(left.cells[index].movement_damage() == right.cells[index].movement_damage());
                CHECK(left.cells[index].age == right.cells[index].age);
                CHECK(left.cells[index].lifetime == right.cells[index].lifetime);
                CHECK(left.cells[index].healing == right.cells[index].healing);
            }
        };
        stampRegions();
        CHECK(cell(area(first), {150, 150}).damage() > 0);
        CHECK(cell(area(first), {650, 450}).damage() > 0);
        exactlyEqual();

        // A hidden-workspace stamp is protection, not a write: replaying it in
        // both grounds must change nothing.
        auto hidden = closing;
        hidden.workspace_visible = false;
        first.stamp({{300, 300, 200, 200}, 1, true, 63}, params, hidden);
        second.stamp({{300, 300, 200, 200}, 1, true, 63}, params, hidden);
        exactlyEqual();

        first.tick(screen(.3));
        second.tick(screen(.3));
        CHECK(cell(area(first), {150, 150}).damage() == 0);  // Short scorch healed (.15s).
        CHECK(cell(area(first), {150, 150}).movement_damage() == 0);
        CHECK(cell(area(first), {650, 450}).damage() > 0);  // Long scorch remains.
        // Bounds shrink to the surviving 600,400..800,600 region (10px cells).
        CHECK(area(first).cell_left == 60 && area(first).cell_top == 40 &&
              area(first).cell_right == 80 && area(first).cell_bottom == 60);
        exactlyEqual();

        // A later write into the healed region expands the bounds and shows.
        scorch(first, closing, {100, 100, 200, 200}, short_params, 64);
        CHECK(cell(area(first), {150, 150}).damage() > 0);
        CHECK(area(first).cell_left == 10 && area(first).cell_top == 10 &&
              area(first).cell_right == 80 && area(first).cell_bottom == 60);

        first.tick(screen(61));
        CHECK(!first.active(1));
        CHECK(total(area(first)) == 0);
        CHECK(area(first).cell_left == CBurnGround::WIDTH &&
              area(first).cell_top == CBurnGround::HEIGHT && area(first).cell_right == 0 &&
              area(first).cell_bottom == 0);
    }
    {
        // Only the top edge recedes; the growing sides must not light the diagonal corners.
        CBurnGround ground;
        ground.tick(screen(0));
        const BurnParams debris = debris_settings();
        const Box fromValue4{200, 200, 100, 100}, toValue4{150, 220, 160, 80};
        move(ground, fromValue4, toValue4, debris, 91);
        const auto &field = area(ground);
        const auto liveValue2 = particles(field);
        CHECK(!liveValue2.empty());
        for (const auto &p : liveValue2) {
            CHECK(p.source.x >= fromValue4.x && p.source.x <= fromValue4.x + fromValue4.w);
            CHECK(p.source.y >= fromValue4.y && p.source.y <= toValue4.y);
        }
        CHECK(cell(field, {205, 205}).movement_damage() > 0);
        CHECK(cell(field, {205, 250}).movement_damage() == 0);
        CHECK(cell(field, {165, 215}).movement_damage() == 0);
    }
    {
        // Zero delta is a no-op: nothing is burned and no debris is born.
        CBurnGround ground;
        ground.tick(screen(0));
        const Box fixed{200, 200, 100, 100};
        move(ground, fixed, fixed, debris_settings(), 92);
        CHECK(!ground.active(1));
    }
    return g_failures == 0 ? 0 : 1;
}
