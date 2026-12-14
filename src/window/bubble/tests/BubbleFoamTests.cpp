#include <array>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <numbers>
#include <stdexcept>

#include "Check.hpp"
#include "window/bubble/BubbleFoam.hpp"

namespace {
    using namespace hyprimate;
    void foam_rejects_invalid_slots() {
        BubbleFoam foam;
        foam.reset(3, {}, 2);
        const int MISSING = foam.nearest({}, 1);
        CHECK(MISSING == -1);
        const int FIRST = foam.spawn({}, {}, .05, 600, 1, 10);
        CHECK(FIRST == 0);
        const int SECOND = foam.spawn({.x = 1, .y = 0}, {}, .03, 600, 1, 10);
        CHECK(SECOND == 1);
        const int FULL = foam.spawn({}, {}, .05, 600, 1, 10);
        CHECK(FULL == -1);

        const BubbleFoam &view = foam;
        for (const int slot : {MISSING, FULL, -3, 2, static_cast<int>(BUBBLE_FOAM_CAPACITY)}) {
            bool mutable_threw = false;
            bool const_threw = false;
            try {
                (void)foam.film(slot);
            } catch (const std::out_of_range &) {
                mutable_threw = true;
            }
            try {
                (void)view.film(slot);
            } catch (const std::out_of_range &) {
                const_threw = true;
            }
            CHECK(mutable_threw && const_threw);
        }
        foam.film(FIRST).fed = true;
        CHECK(view.film(FIRST).live && view.film(FIRST).fed);
        CHECK(view.film(SECOND).live);

        // The mutable film API also permits an invalid recipient; it must not index outside the
        // budget.
        for (const int recipient : {-3, 2, static_cast<int>(BUBBLE_FOAM_CAPACITY)}) {
            foam.film(FIRST).into = recipient;
            foam.step(.001, {}, nullptr);
            CHECK(view.film(FIRST).live && view.film(FIRST).into == -1);
            CHECK(view.film(SECOND).live);
        }
        foam.take(SECOND);
        CHECK(!view.film(SECOND).live);
        foam.reset(4, {}, 1);
        bool stale_threw = false;
        try {
            (void)view.film(SECOND);
        } catch (const std::out_of_range &) {
            stale_threw = true;
        }
        CHECK(stale_threw);
    }

    // Two pressed films coalesce through a neck: the smaller empties into the larger and their
    // air, a volume, is conserved; nothing is merged that never touched.
    void foam_coalescence_conserves_volume() {
        BubbleFoam foam;
        foam.reset(3, {}, 4);
        const int FIRST = foam.spawn({.x = 0, .y = 0}, {}, .05, 600, 1, 10);
        const int SECOND = foam.spawn({.x = .075, .y = 0}, {}, .03, 600, 1, 10);
        const int FAR = foam.spawn({.x = .6, .y = 0}, {}, .03, 600, 1, 10);
        const double VOLUME = std::pow(.05, 3) + std::pow(.03, 3);
        const BubbleFoamFlow STILL;
        for (int i = 0; i < 360 && foam.film(SECOND).live; ++i) {
            foam.step(1.0 / 360, STILL, nullptr);
        }
        CHECK(foam.film(FIRST).live && !foam.film(SECOND).live);
        CHECK(std::abs(std::pow(foam.film(FIRST).radius, 3) - VOLUME) < VOLUME * .02);
        CHECK(foam.film(FAR).live && std::abs(foam.film(FAR).radius - .03) < 1e-9);
    }

    // Drained films rupture on their own schedule rather than all at once.
    void foam_films_rupture_independently() {
        BubbleFoam foam;
        foam.reset(9, {}, 8);
        for (int i = 0; i < 8; ++i) {
            foam.spawn({.x = i * .3, .y = 0}, {}, .02, 600, 1, 10);
        }
        foam.expire(.5);
        const BubbleFoamFlow STILL;
        std::size_t previous = foam.live_count();
        std::size_t distinct = 0;
        for (int i = 0; i < 300; ++i) {
            foam.step(1.0 / 360, STILL, nullptr);
            if (foam.live_count() != previous) {
                ++distinct;
            }
            CHECK(previous - foam.live_count() <= 2);
            previous = foam.live_count();
        }
        CHECK(previous == 0 && distinct >= 4);
    }
    void foam_coincident_contact_matches_separated_contact() {
        BubbleFoam coincident, separated;
        const BubbleFoamParams PARAMS{.interaction = 1, .damping = 0, .buoyancy = 0};
        coincident.reset(7, PARAMS, 2);
        separated.reset(7, PARAMS, 2);
        for (BubbleFoam *foam : {&coincident, &separated}) {
            foam->spawn({}, {}, .05, 600, 1, 10);
            foam->spawn({.x = foam == &coincident ? 0.0 : .001, .y = 0}, {}, .05, 600, 1, 10);
        }
        coincident.step(.001, {}, nullptr);
        separated.step(.001, {}, nullptr);
        // A slight offset establishes that these films repel; exact coincidence must not
        // disable contact altogether.
        CHECK(separated.film(0).velocity.x != separated.film(1).velocity.x);
        CHECK(coincident.film(0).velocity.x != coincident.film(1).velocity.x ||
              coincident.film(0).velocity.y != coincident.film(1).velocity.y);
    }

    void foam_neck_drain_is_scale_independent() {
        BubbleFoam small, large;
        const BubbleFoamParams PARAMS{.interaction = 0, .damping = 0, .buoyancy = 0};
        small.reset(11, PARAMS, 2);
        large.reset(11, PARAMS, 2);
        for (BubbleFoam *foam : {&small, &large}) {
            const double SCALE = foam == &small ? .1 : 1;
            foam->spawn({}, {}, .03 * SCALE, 600, 1, 10);
            foam->spawn({.x = SCALE, .y = 0}, {}, .05 * SCALE, 600, 1, 10);
            foam->film(0).into = 1;
            foam->step(.001, {}, nullptr);
        }
        // Identical dimensionless geometry and elapsed time should drain the same fraction.
        CHECK(small.film(0).live == large.film(0).live);
        CHECK(std::abs(small.film(1).radius / .1 - large.film(1).radius) < 1e-12);
    }

    void foam_retired_recipient_is_not_reused() {
        BubbleFoam foam;
        foam.reset(13, {.interaction = 0, .damping = 0, .buoyancy = 0}, 3);
        const int A = foam.spawn({}, {}, .05, 600, 1, 10);
        const int B = foam.spawn({.x = 1, .y = 0}, {}, .001, 600, 1, 10);
        const int C = foam.spawn({.x = 2, .y = 0}, {}, .05, 600, 1, 10);
        foam.film(A).into = B;
        foam.film(B).into = C;
        foam.step(.01, {}, nullptr);
        CHECK(foam.film(A).live && !foam.film(B).live);
        CHECK(foam.film(A).into == -1);
        const double TOTAL = (2 * std::pow(.05, 3)) + std::pow(.001, 3);
        CHECK(std::abs(std::pow(foam.film(A).radius, 3) + std::pow(foam.film(C).radius, 3) -
                       TOTAL) < 1e-15);
        const int REPLACEMENT = foam.spawn({.x = 3, .y = 0}, {}, .05, 600, 1, 10);
        CHECK(REPLACEMENT == B);
        const double BEFORE = foam.film(REPLACEMENT).radius;
        foam.step(.001, {}, nullptr);
        CHECK(foam.film(A).into == -1);
        CHECK(foam.film(REPLACEMENT).radius == BEFORE);
    }

    void foam_surfacing_does_not_replenish_drained_air() {
        BubbleFoam rising, surfaced;
        const BubbleFoamParams PARAMS{.interaction = 0, .damping = 0, .buoyancy = 0};
        rising.reset(17, PARAMS, 2);
        surfaced.reset(17, PARAMS, 2);
        for (BubbleFoam *foam : {&rising, &surfaced}) {
            foam->spawn({}, {}, .03, 600, 1, 10);
            foam->spawn({.x = 1, .y = 0}, {}, .05, 600, 1, 10);
            foam->film(0).radius = .003;
            foam->film(0).target = .03;
            foam->film(0).into = 1;
            if (foam == &rising) {
                foam->film(0).surfacing = 0;
                foam->film(0).surface_rate = 0;
            }
        }
        for (int i = 0; i < 10; ++i) {
            rising.step(.01, {}, nullptr);
            surfaced.step(.01, {}, nullptr);
        }
        const auto volume = [](const BubbleFoam &foam) {
            return std::pow(foam.film(0).radius, 3) + std::pow(foam.film(1).radius, 3);
        };
        CHECK(std::abs(volume(rising) - volume(surfaced)) < 1e-12);
    }
    // A neck cancelled after partial transfer must not let surfacing recreate the air that
    // already crossed; a film that never drained keeps its natural surfacing growth.
    void foam_cancelled_neck_does_not_regenerate_drained_air() {
        BubbleFoam foam;
        foam.reset(23, {.interaction = 0, .damping = 0, .buoyancy = 0}, 3);
        const int DONOR = foam.spawn({}, {}, .03, 600, 0, 10);
        const int RECIPIENT = foam.spawn({.x = 1, .y = 0}, {}, .05, 600, 1, 10);
        const int UNDRAINED = foam.spawn({.x = 2, .y = 0}, {}, .03, 600, 0, 10);
        CHECK(DONOR == 0 && RECIPIENT == 1 && UNDRAINED == 2);
        foam.film(DONOR).radius = .02;
        foam.film(DONOR).target = .03;
        foam.film(DONOR).surface_rate = 2;
        foam.film(DONOR).into = RECIPIENT;
        foam.film(UNDRAINED).surface_rate = 2;
        for (int i = 0; i < 3; ++i) {
            foam.step(.01, {}, nullptr);
        }
        CHECK(
            foam.film(DONOR).live && foam.film(DONOR).radius > 0 && foam.film(DONOR).radius < .02);
        const double DRAINED_RADIUS = foam.film(DONOR).radius;
        const double UNDRAINED_RADIUS = foam.film(UNDRAINED).radius;
        (void)foam.take(RECIPIENT);
        CHECK(foam.film(DONOR).into == -1);
        for (int i = 0; i < 20; ++i) {
            foam.step(.05, {}, nullptr);
        }
        CHECK(foam.film(DONOR).radius == DRAINED_RADIUS);
        CHECK(foam.film(UNDRAINED).radius > UNDRAINED_RADIUS && foam.film(UNDRAINED).radius > .02);
    }

    void foam_body_transfer_credits_projected_area() {
        BubbleFoam foam;
        foam.reset(19, {.interaction = 0, .damping = 0, .buoyancy = 0}, 1);
        const double RADIUS = .03;
        const int DONOR = foam.spawn({}, {}, RADIUS, 600, 1, 10);
        foam.film(DONOR).into = BubbleFoam::INTO_BODY;
        BubbleFoamBody body{.mass = 1, .room = 1};
        foam.step(.001, {}, &body);
        const double FRACTION = 1 - std::exp(-45 * .001);
        const double EXPECTED_AREA = std::numbers::pi * RADIUS * RADIUS * FRACTION;
        CHECK(std::abs(body.absorbed - EXPECTED_AREA) < EXPECTED_AREA * 1e-12);
        CHECK(std::abs(std::pow(foam.film(DONOR).radius, 3) -
                       std::pow(RADIUS, 3) * (1 - FRACTION)) < std::pow(RADIUS, 3) * 1e-12);
    }

    void foam_small_capacity_preserves_film_type_and_slots() {
        static_assert(std::same_as<BubbleFoam::Film, FoamFilm>);
        static_assert(std::same_as<WakeBubbleFoam::Film, FoamFilm>);
        static_assert(std::same_as<BubbleFoam::Film, WakeBubbleFoam::Film>);
        static_assert(sizeof(WakeBubbleFoam) < sizeof(BubbleFoam));
        static_assert(WakeBubbleFoam::kCapacity == BUBBLE_WAKE_FOAM_CAPACITY);
        static_assert(BubbleFoam::kCapacity == BUBBLE_FOAM_CAPACITY);

        WakeBubbleFoam foam;
        foam.reset(29, {}, 1000);
        // The caller budget saturates at the instance's own slots, never at 160.
        CHECK(foam.capacity() == BUBBLE_WAKE_FOAM_CAPACITY);
        std::array<int, BUBBLE_WAKE_FOAM_CAPACITY> slots{};
        for (std::size_t i = 0; i < BUBBLE_WAKE_FOAM_CAPACITY; ++i) {
            slots[i] = foam.spawn({.x = static_cast<double>(i), .y = 0}, {}, .05, 600, 1, 10);
            CHECK(slots[i] == static_cast<int>(i));
        }
        CHECK(foam.spawn({}, {}, .05, 600, 1, 10) == -1);
        CHECK(foam.live_count() == BUBBLE_WAKE_FOAM_CAPACITY);

        const FoamFilm *first = &foam.film(slots[0]);
        const FoamFilm *third = &foam.film(slots[2]);
        const double first_radius = foam.film(slots[0]).radius;
        FoamFilm taken = foam.take(slots[1]);
        CHECK(taken.live);
        CHECK(!foam.film(slots[1]).live);
        CHECK(foam.spawn({.x = 100, .y = 0}, {}, .05, 600, 1, 10) == slots[1]);
        // Reusing a retired slot must not move or alter a surviving film.
        CHECK(&foam.film(slots[0]) == first && &foam.film(slots[2]) == third);
        CHECK(foam.film(slots[0]).live && foam.film(slots[0]).radius == first_radius);
        CHECK(foam.film(slots[2]).live);

        const WakeBubbleFoam &view = foam;
        for (const int slot : {-1,
                 static_cast<int>(BUBBLE_WAKE_FOAM_CAPACITY),
                 static_cast<int>(BUBBLE_FOAM_CAPACITY)}) {
            bool mutable_threw = false;
            bool const_threw = false;
            try {
                (void)foam.film(slot);
            } catch (const std::out_of_range &) {
                mutable_threw = true;
            }
            try {
                (void)view.film(slot);
            } catch (const std::out_of_range &) {
                const_threw = true;
            }
            CHECK(mutable_threw && const_threw);
        }
        // An out-of-instance recipient is cleared by step instead of indexing past 24 slots.
        for (const int recipient :
            {static_cast<int>(BUBBLE_WAKE_FOAM_CAPACITY), static_cast<int>(BUBBLE_FOAM_CAPACITY)}) {
            foam.film(slots[0]).into = recipient;
            foam.step(.001, {}, nullptr);
            CHECK(view.film(slots[0]).live && view.film(slots[0]).into == -1);
        }

        foam.reset(31, {}, 2);
        CHECK(foam.capacity() == 2);
        CHECK(foam.spawn({}, {}, .05, 600, 1, 10) == 0);
        CHECK(foam.spawn({.x = 1, .y = 0}, {}, .05, 600, 1, 10) == 1);
        CHECK(foam.spawn({.x = 2, .y = 0}, {}, .05, 600, 1, 10) == -1);
        bool stale_threw = false;
        try {
            (void)view.film(2);
        } catch (const std::out_of_range &) {
            stale_threw = true;
        }
        CHECK(stale_threw);
    }
}  // namespace

int main() {
    foam_coalescence_conserves_volume();
    foam_films_rupture_independently();
    foam_rejects_invalid_slots();
    foam_coincident_contact_matches_separated_contact();
    foam_neck_drain_is_scale_independent();
    foam_retired_recipient_is_not_reused();
    foam_surfacing_does_not_replenish_drained_air();
    foam_cancelled_neck_does_not_regenerate_drained_air();
    foam_body_transfer_credits_projected_area();
    foam_small_capacity_preserves_film_type_and_slots();
    return g_failures == 0 ? 0 : 1;
}
