#include <algorithm>
#include <cmath>
#include <numbers>

#include "window/bubble/BubbleFoam.hpp"

namespace hyprimate {
    namespace {
        constexpr double PI_VALUE = std::numbers::pi;
        // Quadrupole direction of a contact normal: the outline mode it excites.
        Vec2 mode(Vec2 n) {
            return {.x = (n.x * n.x) - (n.y * n.y), .y = 2 * n.x * n.y};
        }

        // Liquid drag relaxes a film toward the local flow; contact forces act through it, so
        // overlaps resolve at a rate rather than by impulse.
        constexpr double K_DRAG = 9;
        // Contact stiffness and capillary attraction (floating bubbles cluster), per unit overlap.
        constexpr double K_REPEL = 190, K_ATTRACT = 90;
        // Deformation beyond this fraction of the smaller radius is not elastic: it is resolved
        // positionally, so dense rafts pack instead of stacking.
        constexpr double K_HARD_OVERLAP = .35;
        // Rates per unit time: neck flow during coalescence and a ruptured film's retraction.
        constexpr double K_NECK_RATE = 45, K_BURST_RATE = 20;
        // A vanishing neck remnant is relative to its receiver, not to the owner's units.
        constexpr double K_LAST_NECK_RATIO = .08;
        // n = 2 shape oscillator of a small film: frequency and damping ratio.
        constexpr double K_SHAPE_FREQUENCY = 55, K_SHAPE_DAMPING = .35;
    }  // namespace

    double bubble_box_reach(Vec2 half, double corner, Vec2 n) {
        // Ray/rounded-box intersection, including the circular corner.
        const double absX = std::abs(n.x);
        const double absY = std::abs(n.y);
        double distance = std::min(half.x / std::max(absX, 1e-12), half.y / std::max(absY, 1e-12));
        const double cornerX = half.x - corner;
        const double cornerY = half.y - corner;
        if (absX * distance > cornerX && absY * distance > cornerY) {
            const double projection = (absX * cornerX) + (absY * cornerY);
            distance = projection + std::sqrt(std::max(0.0,
                                        (projection * projection) - (cornerX * cornerX) -
                                            (cornerY * cornerY) + (corner * corner)));
        }
        return distance;
    }

    Vec2 BubbleFoamFlow::velocity(Vec2 point) const {
        Vec2 result = drift;
        const Vec2 delta = vec_subtract(point, source);
        // A 2D source: outflow spreads over circles around it; the core keeps it finite.
        const double radiusSquared = vec_dot(delta, delta) + (.04 * .04);
        result = vec_add(result, vec_scale(delta, outflow / (2 * PI_VALUE * radiusSquared)));
        for (const auto &eddy : eddies) {
            if (eddy.circulation == 0) {
                continue;
            }
            const Vec2 offset = vec_subtract(point, eddy.centre);
            const double strength =
                eddy.circulation /
                (2 * PI_VALUE * (vec_dot(offset, offset) + (eddy.core * eddy.core)));
            result = vec_add(result, Vec2{.x = -offset.y * strength, .y = offset.x * strength});
        }
        return result;
    }

    template <std::size_t Slots>
    void BubbleFoamImpl<Slots>::reset(
        std::uint64_t seed, const BubbleFoamParams &params, std::size_t budget) {
        const BubbleFoamParams copiedParams = params;
        this->reset();
        this->params = copiedParams;
        this->budget = std::min(budget, films.size());
        random = seed ^ 0xA0761D6478BD642FULL;
    }

    template <std::size_t Slots>
    int BubbleFoamImpl<Slots>::spawn(Vec2 position,
        Vec2 velocity,
        double radius,
        double thickness,
        double surfacing,
        double life) {
        if (!(radius > 0) || !std::isfinite(position.x) || !std::isfinite(position.y)) {
            return -1;
        }
        for (std::size_t i = 0; i < budget; ++i) {
            auto &film = films[i];
            if (film.live) {
                continue;
            }
            film = {};
            film.live = true;
            film.position = position;
            film.velocity = velocity;
            film.target = radius;
            film.surfacing = std::clamp(surfacing, 0.0, 1.0);
            film.radius = radius * (.3 + (.7 * smoothstep(0, 1, film.surfacing)));
            film.surface_rate = 1 / (.035 + (.05 * unit_draw(random)));
            film.thickness = thickness;
            film.seed = unit_draw(random);
            film.phase = 6 * unit_draw(random);
            film.life = std::max(.02, life);
            film.drainage = .25 + (.75 * unit_draw(random));
            film.adhesion = .6 + (.8 * unit_draw(random));
            return static_cast<int>(i);
        }
        return -1;
    }

    template <std::size_t Slots>
    void BubbleFoamImpl<Slots>::inflate(int slot, double volume) {
        if (slot < 0 || static_cast<std::size_t>(slot) >= budget || !(volume > 0)) {
            return;
        }
        auto &film = films[static_cast<std::size_t>(slot)];
        if (!film.live) {
            return;
        }
        film.radius = std::cbrt((film.radius * film.radius * film.radius) + volume);
        film.target = std::max(film.target, film.radius);
    }

    template <std::size_t Slots>
    void BubbleFoamImpl<Slots>::set_fed(int slot, bool fed) {
        if (slot < 0 || static_cast<std::size_t>(slot) >= budget) {
            return;
        }
        films[static_cast<std::size_t>(slot)].fed = fed;
    }

    template <std::size_t Slots>
    void BubbleFoamImpl<Slots>::expire(double within) {
        for (auto &film : films) {
            if (!film.live || film.fed || film.burst > 0) {
                continue;
            }
            film.life =
                std::min(film.life, film.age + (std::max(0.0, within) * (.25 + (.7 * film.seed))));
        }
    }

    template <std::size_t Slots>
    BubbleFoamImpl<Slots>::Film BubbleFoamImpl<Slots>::take(int slot) {
        if (slot < 0 || static_cast<std::size_t>(slot) >= budget) {
            return {};
        }
        const auto index = static_cast<std::size_t>(slot);
        const FoamFilm taken = films[index];
        retire(index);
        return taken;
    }

    template <std::size_t Slots>
    void BubbleFoamImpl<Slots>::retire(std::size_t slot) noexcept {
        films[slot] = {};
        // No surviving donor may address this slot after it is reused.
        for (std::size_t index = 0; index < budget; ++index) {
            if (films[index].into == static_cast<int>(slot)) {
                films[index].into = -1;
            }
        }
    }

    template <std::size_t Slots>
    void BubbleFoamImpl<Slots>::scale(Vec2 axis) {
        for (auto &film : films) {
            film.position = {.x = film.position.x * axis.x, .y = film.position.y * axis.y};
            film.velocity = {.x = film.velocity.x * axis.x, .y = film.velocity.y * axis.y};
        }
    }

    template <std::size_t Slots>
    int BubbleFoamImpl<Slots>::nearest(Vec2 point, double reach) const {
        int best = -1;
        double best_gap = reach;
        for (std::size_t i = 0; i < budget; ++i) {
            const auto &film = films[i];
            if (!film.live || film.burst > 0 || film.into != -1) {
                continue;
            }
            const double gap = vec_length(vec_subtract(film.position, point)) - film.radius;
            if (gap <= best_gap) {
                best_gap = gap;
                best = static_cast<int>(i);
            }
        }
        return best;
    }

    template <std::size_t Slots>
    std::size_t BubbleFoamImpl<Slots>::live_count() const {
        return static_cast<std::size_t>(std::count_if(
            films.begin(), films.end(), [](const FoamFilm &film) { return film.live; }));
    }

    template <std::size_t Slots>
    void BubbleFoamImpl<Slots>::interact(double elapsed) {
        const double interactionValue = params.interaction;
        for (std::size_t i = 0; i < budget; ++i) {
            auto &first = films[i];
            if (!first.live || first.burst > 0) {
                continue;
            }
            for (std::size_t j = i + 1; j < budget; ++j) {
                auto &second = films[j];
                if (!second.live || second.burst > 0) {
                    continue;
                }
                // A coalescing pair is one film already: the neck, not contact, governs it.
                if (first.into == static_cast<int>(j) || second.into == static_cast<int>(i)) {
                    continue;
                }
                const Vec2 delta = vec_subtract(second.position, first.position);
                // Even attraction cannot reach twice the sum of positive radii.
                // This conservative axis test skips only provably disjoint pairs;
                // it leaves contact order and every surviving calculation unchanged.
                const double far = 2 * (first.radius + second.radius);
                if (first.radius >= 0 && second.radius >= 0 &&
                    (std::abs(delta.x) > far || std::abs(delta.y) > far)) {
                    continue;
                }
                const double distance = vec_length(delta);
                const double small = std::min(first.radius, second.radius);
                const double overlap = first.radius + second.radius - distance;
                if (overlap <= -.6 * small) {
                    continue;
                }
                // As with body contact, choose a stable axis at coincident centres.
                const Vec2 normal =
                    distance >= 1e-9 ? vec_scale(delta, 1 / distance) : Vec2{.x = 1, .y = 0};
                // Wetted area sets the share of a contact each film takes.
                const double massFirst = first.radius * first.radius;
                const double massSecond = second.radius * second.radius;
                const double weightFirst = massSecond / (massFirst + massSecond);
                const double weightSecond = massFirst / (massFirst + massSecond);
                const double adhesionValue = std::min(first.adhesion, second.adhesion);
                const double accel = overlap > 0 ? interactionValue * K_REPEL * overlap
                                                 : -interactionValue * K_ATTRACT * adhesionValue *
                                                       (overlap + (.6 * small)) *
                                                       std::min(1.0, -overlap / (.15 * small));
                first.velocity =
                    vec_subtract(first.velocity, vec_scale(normal, accel * weightFirst * elapsed));
                second.velocity =
                    vec_add(second.velocity, vec_scale(normal, accel * weightSecond * elapsed));
                // Adhesion holds touching films at a shared wall; that counts as contact.
                const double touch = overlap + (.08 * small);
                if (touch <= 0) {
                    continue;
                }
                if (overlap > 0) {
                    const double hard = std::min(overlap - (K_HARD_OVERLAP * small), .1 * small);
                    if (hard > 0) {
                        first.position =
                            vec_subtract(first.position, vec_scale(normal, hard * weightFirst));
                        second.position =
                            vec_add(second.position, vec_scale(normal, hard * weightSecond));
                    }
                    // Both outlines flatten along the shared wall.
                    const Vec2 shapeMode = mode(normal);
                    first.squash_rate = vec_subtract(first.squash_rate,
                        vec_scale(shapeMode,
                            K_SHAPE_FREQUENCY * K_SHAPE_FREQUENCY *
                                std::min(.25, overlap / (2 * first.radius)) * elapsed));
                    second.squash_rate = vec_subtract(second.squash_rate,
                        vec_scale(shapeMode,
                            K_SHAPE_FREQUENCY * K_SHAPE_FREQUENCY *
                                std::min(.25, overlap / (2 * second.radius)) * elapsed));
                }
                if (first.into != -1 || second.into != -1) {
                    continue;
                }
                // The film between them drains while they touch, then ruptures; pressing speeds it.
                // A smaller film's higher Laplace pressure drives it into the larger one sooner.
                const double ratio = small / std::max(first.radius, second.radius);
                const double pressed = std::min(1.0, touch / (.25 * small));
                const double drainageValue = std::min(first.drainage, second.drainage);
                // Air flows into the fed film from every bubble it presses: it coarsens fastest.
                const double hazard = elapsed * pressed * (1 + (2.5 * (1 - ratio))) /
                                      drainageValue * (first.fed || second.fed ? 4 : 1);
                if (unit_draw(random) < hazard) {
                    // Air flows into a fed film; otherwise the smaller film empties.
                    FoamFilm &donor = first.fed ? second
                                      : second.fed
                                          ? first
                                          : (first.radius < second.radius ? first : second);
                    donor.into = static_cast<int>(&donor == &first ? j : i);
                }
            }
        }
    }

    template <std::size_t Slots>
    void BubbleFoamImpl<Slots>::meet(double elapsed, BubbleFoamBody &body) {
        const double interactionValue = params.interaction;
        const double bodyMass = std::max(body.mass, 1e-6);
        for (std::size_t i = 0; i < budget; ++i) {
            auto &film = films[i];
            if (!film.live || film.burst > 0 || film.into != -1) {
                continue;
            }
            const Vec2 delta = vec_subtract(film.position, body.centre);
            const double dist = vec_length(delta);
            const Vec2 normal = dist > 1e-9 ? vec_scale(delta, 1 / dist) : Vec2{.x = 1, .y = 0};
            const double edge = bubble_box_reach(body.half, body.corner, normal);
            const double overlap = edge + film.radius - dist;
            if (overlap <= -.6 * film.radius) {
                continue;
            }
            // Contact is with an inflating membrane, not a stationary obstacle: its outward speed
            // must push neighbours before its expansion engulfs them.
            const double surfaceSpeed =
                (edge - bubble_box_reach(body.previous_half, body.previous_corner, normal)) /
                elapsed;
            const double compression = std::max(0.0, overlap);
            const double relative =
                vec_dot(vec_subtract(film.velocity, body.velocity), normal) - surfaceSpeed;
            const double accel = overlap > 0 ? interactionValue * K_REPEL * compression
                                             : -interactionValue * K_ATTRACT * film.adhesion *
                                                   (overlap + (.6 * film.radius)) *
                                                   std::min(1.0, -overlap / (.15 * film.radius));
            const double massValue = film.radius * film.radius;
            film.velocity = vec_add(film.velocity, vec_scale(normal, accel * elapsed));
            // An advancing wall carries a pressed film with it (an inelastic push), so the film is
            // shoved aside continuously instead of being caught and expelled.
            if (overlap > 0 && relative < 0) {
                film.velocity = vec_subtract(film.velocity, vec_scale(normal, relative));
            }
            body.velocity = vec_subtract(body.velocity,
                vec_scale(normal, accel * elapsed * std::min(1.0, massValue / bodyMass)));
            if (overlap <= 0) {
                continue;
            }
            if (overlap > film.radius * 1.2 && body.room > 0) {
                // Overrun by the wall: it is already inside, so it joins the body.
                film.into = INTO_BODY;
                continue;
            }
            const double hard = compression - (K_HARD_OVERLAP * film.radius);
            if (hard > 0) {
                film.position =
                    vec_add(film.position, vec_scale(normal, std::min(hard, .1 * film.radius)));
            }
            const Vec2 shapeMode = mode(normal);
            film.squash_rate = vec_subtract(film.squash_rate,
                vec_scale(shapeMode,
                    K_SHAPE_FREQUENCY * K_SHAPE_FREQUENCY *
                        std::min(.3, compression / (2 * film.radius)) * elapsed));
            const double drive = (compression * 12) + (std::abs(relative) * .15);
            body.stir += drive * elapsed;
            body.quadrupole = vec_add(body.quadrupole, vec_scale(shapeMode, drive * elapsed));
            const double pressed = std::min(1.0, compression / (.2 * film.radius));
            if (body.room > 0 && unit_draw(random) < elapsed * pressed * 1.2 / film.drainage) {
                film.into = INTO_BODY;
            }
        }
    }

    template <std::size_t Slots>
    void BubbleFoamImpl<Slots>::coalesce(double elapsed, BubbleFoamBody *body) {
        const double flowRate = 1 - std::exp(-K_NECK_RATE * elapsed);
        for (std::size_t i = 0; i < budget; ++i) {
            auto &film = films[i];
            if (!film.live || film.into == -1) {
                continue;
            }
            const double volume = film.radius * film.radius * film.radius;
            double moved = volume * flowRate;
            if (film.into == INTO_BODY) {
                if (body == nullptr) {
                    film.into = -1;
                    continue;
                }
                const double cutoff = K_LAST_NECK_RATIO * film.target;
                if (volume - moved < cutoff * cutoff * cutoff) moved = volume;
                // The body is a flattened film: it receives projected area. A body that has filled
                // its space cannot take more; the film stays a separate bubble.
                const double area = PI_VALUE * film.radius * film.radius * (moved / volume);
                const double accepted = std::min(area, std::max(0.0, body->room - body->absorbed));
                if (accepted <= 0) {
                    film.into = -1;
                    continue;
                }
                moved *= accepted / area;
                body->absorbed += accepted;
                body->velocity = vec_add(body->velocity,
                    vec_scale(vec_subtract(film.velocity, body->velocity),
                        std::min(1.0, accepted / std::max(body->mass, 1e-6))));
                body->stir += accepted * 30;
                const Vec2 pull = vec_subtract(body->centre, film.position);
                film.velocity = vec_add(film.velocity, vec_scale(pull, 14 * elapsed));
            } else {
                if (film.into < 0 || static_cast<std::size_t>(film.into) >= budget) {
                    film.into = -1;
                    continue;
                }
                auto &recipient = films[static_cast<std::size_t>(film.into)];
                if (!recipient.live || recipient.burst > 0) {
                    film.into = -1;
                    continue;
                }
                // A film already draining cannot be a stable recipient for another neck.
                if (recipient.into != -1) {
                    film.into = -1;
                    continue;
                }
                const double cutoff = K_LAST_NECK_RATIO * recipient.radius;
                if (volume - moved < cutoff * cutoff * cutoff) moved = volume;
                const double recipientVolume =
                    recipient.radius * recipient.radius * recipient.radius;
                // Momentum and air both pass through the neck; the drained film is drawn in.
                recipient.velocity =
                    vec_scale(vec_add(vec_scale(recipient.velocity, recipientVolume),
                                  vec_scale(film.velocity, moved)),
                        1 / (recipientVolume + moved));
                recipient.radius = std::cbrt(recipientVolume + moved);
                recipient.target = std::max(recipient.target, recipient.radius);
                const Vec2 axis = vec_subtract(film.position, recipient.position);
                const double axisLength = vec_length(axis);
                if (axisLength > 1e-9) {
                    // The merged film rings: stretched along the neck, then oscillating back.
                    recipient.squash_rate = vec_add(recipient.squash_rate,
                        vec_scale(mode(vec_scale(axis, 1 / axisLength)),
                            4 * moved / (recipientVolume + moved)));
                    film.velocity = vec_add(film.velocity, vec_scale(axis, -14 * elapsed));
                }
            }
            if (moved > 0) {
                film.drained = true;
            }
            const double remaining = std::max(0.0, volume - moved);
            film.radius = std::cbrt(remaining);
            if (remaining == 0) {
                retire(i);
            }
        }
    }

    template <std::size_t Slots>
    void BubbleFoamImpl<Slots>::step(
        double elapsed, const BubbleFoamFlow &flow, BubbleFoamBody *body) {
        if (!(elapsed > 0)) {
            return;
        }
        if (body != nullptr) {
            body->absorbed = body->stir = 0, body->quadrupole = {};
        }
        interact(elapsed);
        if (body != nullptr) {
            meet(elapsed, *body);
        }
        coalesce(elapsed, body);
        const double drag = 1 - std::exp(-K_DRAG * params.damping * elapsed);
        const Vec2 rise{.x = 0, .y = -.05 * params.buoyancy};
        for (std::size_t index = 0; index < budget; ++index) {
            auto &film = films[index];
            if (!film.live) {
                continue;
            }
            film.age += elapsed;
            if (film.surfacing < 1) {
                film.surfacing = std::min(1.0, film.surfacing + (film.surface_rate * elapsed));
                // The surfacing envelope must not replenish air already draining through a neck,
                // nor air transferred before that neck was cancelled.
                if (!film.drained && film.into == -1) {
                    film.radius = std::max(
                        film.radius, film.target * (.3 + (.7 * smoothstep(0, 1, film.surfacing))));
                }
            }
            if (film.fed) {
                film.life = std::max(film.life, film.age + .05);
            }
            if (film.burst > 0 || (film.age >= film.life && film.into == -1)) {
                film.burst += elapsed * K_BURST_RATE;
                if (film.burst >= 1) {
                    retire(index);
                    continue;
                }
            }
            // The liquid carries it; larger films sit deeper in the flow and lag it slightly.
            const Vec2 carried = vec_add(flow.velocity(film.position), rise);
            film.velocity =
                vec_add(film.velocity, vec_scale(vec_subtract(carried, film.velocity), drag));
            if (flow.confine.x > 0 && flow.confine.y > 0) {
                // Soft confinement: films may protrude past the region but are drawn back.
                const double wallX =
                    std::abs(film.position.x) - flow.confine.x - (.5 * film.radius);
                const double wallY =
                    std::abs(film.position.y) - flow.confine.y - (.5 * film.radius);
                if (wallX > 0) {
                    film.velocity.x -= std::copysign(60 * wallX * elapsed, film.position.x);
                }
                if (wallY > 0) {
                    film.velocity.y -= std::copysign(60 * wallY * elapsed, film.position.y);
                }
            }
            film.position = vec_add(film.position, vec_scale(film.velocity, elapsed));
            const double frequency = K_SHAPE_FREQUENCY;
            film.squash_rate = vec_add(film.squash_rate,
                vec_scale(vec_add(vec_scale(film.squash, -frequency * frequency),
                              vec_scale(film.squash_rate, -2 * K_SHAPE_DAMPING * frequency)),
                    elapsed));
            film.squash = vec_add(film.squash, vec_scale(film.squash_rate, elapsed));
            film.flow += elapsed * (1 + (6 * vec_length(film.squash)));
        }
    }

    template <std::size_t Slots>
    std::size_t BubbleFoamImpl<Slots>::write(
        std::span<BubbleMicro> out, double unit, Vec2 axis, double flow_phase) const {
        std::size_t count = 0;
        for (std::size_t i = 0; i < budget && i < out.size(); ++i) {
            auto &micro = out[i];
            micro = {};
            micro.visibility = 0;
            const auto &film = films[i];
            if (!film.live) {
                continue;
            }
            count = i + 1;
            micro.centre = {
                .x = film.position.x * axis.x * unit, .y = film.position.y * axis.y * unit};
            micro.anchor = micro.centre;
            micro.radius = film.radius * unit;
            micro.growth = film.surfacing;
            micro.collapse = film.burst;
            // Drainage thins the wall toward rupture; its colour follows.
            micro.thickness = film.thickness * (1 - (.45 * smoothstep(0, 1, film.age / film.life)));
            micro.seed = film.seed;
            micro.flow = flow_phase + film.phase + film.flow;
            micro.visibility = 1;
            micro.squash = {.x = std::clamp(film.squash.x, -.14, .14),
                .y = std::clamp(film.squash.y, -.14, .14)};
        }
        return count;
    }
    template class BubbleFoamImpl<BUBBLE_FOAM_CAPACITY>;
    template class BubbleFoamImpl<BUBBLE_WAKE_FOAM_CAPACITY>;
}  // namespace hyprimate
