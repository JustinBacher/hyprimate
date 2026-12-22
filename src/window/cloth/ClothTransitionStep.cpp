#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>

#include "window/cloth/ClothTransitionStep.hpp"

namespace hyprimate::cloth_detail {
    namespace {
        constexpr double RADIUS = 0.002;
        constexpr std::uint64_t BASE_SEED = 0xC1074F1A77E2ULL;
        constexpr double MID = 28.0;
    }  // namespace

    double edge_gap(Box window, Box screen, Edge edge) noexcept {
        double gap = 0;
        switch (edge) {
            case Edge::Top:
                gap = (window.y - screen.y) / window.h;
                break;
            case Edge::Bottom:
                gap = (screen.y + screen.h - window.y - window.h) / window.h;
                break;
            case Edge::Left:
                gap = (window.x - screen.x) / window.w;
                break;
            case Edge::Right:
                gap = (screen.x + screen.w - window.x - window.w) / window.w;
                break;
        }
        return std::max(0.0, gap);
    }

    void open_start(Edge edge, double gap, SheetGrid &positions, SheetGrid &velocities) noexcept {
        const auto &rest = rest_grid();
        if (edge == Edge::Top) {
            constexpr double squeeze = 0.62;
            const double dz = std::sqrt(1 - squeeze * squeeze) / SHEET_CELLS;
            std::array<double, GRID> z{};
            for (int j = 1; j < GRID; ++j)
                z[static_cast<std::size_t>(j)] =
                    z[static_cast<std::size_t>(j - 1)] + (((j / 6) % 2 == 0) ? dz : -dz);
            const double minZ = *std::min_element(z.begin(), z.end());
            const double shift = 46.0 / 560.0 - minZ;
            for (int j = 0; j < GRID; ++j) {
                for (int i = 0; i < GRID; ++i) {
                    auto &p = positions[index(i, j)];
                    p.x = rest[index(i, j)].x;
                    p.y = -(static_cast<double>(j) / SHEET_CELLS) * squeeze + gap + squeeze +
                          40.0 / 560.0 + (50.0 / 560.0) * (static_cast<double>(i) / SHEET_CELLS);
                    p.z = z[static_cast<std::size_t>(j)] + shift;
                    velocities[index(i, j)] = {0, -900.0 / 560.0, 0};
                }
            }
        } else if (edge == Edge::Right || edge == Edge::Left) {
            const double sign = edge == Edge::Right ? 1.0 : -1.0;
            const double shiftValue = sign * (gap + 1.0 + 30.0 / 840.0);
            for (std::size_t v = 0; v < positions.size(); ++v) {
                positions[v] = rest[v];
                positions[v].x += shiftValue;
                velocities[v] = {-2.0 * shiftValue / 0.56, 0, 0};
            }
        } else {  // Bottom
            const double lift = gap + 1.0 + 30.0 / 560.0;
            const double vy = std::sqrt(2.0 * GRAVITY * (lift + 90.0 / 560.0));
            for (int j = 0; j < GRID; ++j) {
                for (int i = 0; i < GRID; ++i) {
                    const std::size_t vValue = index(i, j);
                    positions[vValue] = rest[vValue];
                    positions[vValue].y -= lift;
                    velocities[vValue] = {
                        (60.0 / 840.0) * (static_cast<double>(i) / SHEET_CELLS - 0.5),
                        vy,
                        (220.0 / 560.0) * (static_cast<double>(j) / SHEET_CELLS)};
                }
            }
        }
    }

    double scale_inherited_velocity(SheetGrid &velocity, double rate) noexcept {
        constexpr double maxSpeed = 500;
        double maximum = 0;
        for (auto &v : velocity) {
            const double component = std::max({std::abs(v.x), std::abs(v.y), std::abs(v.z)});
            if (component > 0) {
                const Vec3 direction{v.x / component, v.y / component, v.z / component};
                const double length = std::hypot(direction.x, direction.y, direction.z);
                const double scaled = component / rate;
                if (!std::isfinite(scaled) || scaled > maxSpeed / length)
                    v = mul(direction, maxSpeed / length);
                else
                    v = mul(v, 1 / rate);
            }
            maximum = std::max(maximum, std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z));
        }
        return maximum;
    }

    TransitionDrive transition_drive(const ClothParams &params, std::uint64_t seed) noexcept {
        std::uint64_t base = BASE_SEED, random = seed;
        const auto draw = [&] {
            const double fixed = unit_draw(base), varied = unit_draw(random);
            return fixed + params.variation * (varied - fixed);
        };
        TransitionDrive drive;
        drive.flutter = params.flutter;
        drive.phase_a = 2 * std::numbers::pi * draw();
        drive.phase_b = 2 * std::numbers::pi * draw();
        drive.freq_a = 9 + 4 * draw();
        return drive;
    }

    TransitionStepper::TransitionStepper(Transition kind,
        Edge edge,
        const SheetGrid &start,
        const SheetGrid &velocity,
        double gap,
        double max_initial_speed,
        TransitionDrive drive,
        std::span<const Box> obstacles)
        : m_start(start),
          m_rest(rest_grid()),
          m_solver(
              m_rest,
              start,
              velocity,
              [&] {
                  std::array<float, SHEET_GRID_VERTICES> masses{};
                  for (int j = 0; j < GRID; ++j)
                      for (int i = 0; i < GRID; ++i) masses[index(i, j)] = cloth_inverse_mass(j);
                  return masses;
              }(),
              cloth::MutablePins{}),
          m_drive(drive),
          m_kind(kind),
          m_edge(edge),
          m_gap(gap),
          m_length(transition_length(kind)),
          m_max_initial_speed(max_initial_speed) {
        // Grip vertex.
        if (kind == Transition::Open && (edge == Edge::Right || edge == Edge::Left)) {
            m_grip_column = edge == Edge::Right ? 0 : SHEET_CELLS;
            m_grip_vertex = index(m_grip_column, 0);
        } else if (kind == Transition::Close && edge == Edge::Bottom)
            m_grip_vertex = index(28, SHEET_CELLS);
        else if (kind == Transition::Close && edge == Edge::Top)
            m_grip_vertex = index(28, 0);
        else if (kind == Transition::Close && edge == Edge::Right)
            m_grip_vertex = index(SHEET_CELLS, 0);
        else if (kind == Transition::Close && edge == Edge::Left)
            m_grip_vertex = index(0, 0);
        m_grip_start = to_point(start[m_grip_vertex]);
        // Clamp the shared drive velocity to the solver speed cap: the handed-over
        // velocity may exceed it after rate conversion, but the hooked row must
        // not outrun the sheet it is gripping.
        {
            const float length = std::sqrt(
                velocity.front().x * velocity.front().x + velocity.front().y * velocity.front().y);
            const float scale = length > 50.0 ? 50.0F / length : 1.0F;
            m_top_velocity = {static_cast<float>(velocity.front().x) * scale,
                static_cast<float>(velocity.front().y) * scale,
                0.F};
        }

        const auto count = std::min(obstacles.size(), m_boxes.size());
        for (std::size_t i = 0; i < count; ++i) {
            const auto &o = obstacles[i];
            m_boxes[i] = {to_point({o.x + o.w / 2, o.y + o.h / 2, -.485F}),
                to_point({o.w / 2, o.h / 2, .515F})};
        }
        m_settings = {.gravity = static_cast<float>(-GRAVITY),
            .damping = 0.6F,
            .speed_cap = 50.0F,
            .boxes = std::span(m_boxes).first(count),
            .backing = {{0, 0, 1}, 1.F + static_cast<float>(-1 - 2 * RADIUS)},
            .radius = static_cast<float>(RADIUS),
            .friction = std::sqrt(0.3F * 0.2F)};
        if (drive.flutter > 0) {
            int column = 0;
            for (auto &gust : m_gust_columns)
                gust = std::sin(8 * std::numbers::pi * column++ / SHEET_CELLS + drive.phase_a);
        }
        if (kind == Transition::Open && (edge == Edge::Right || edge == Edge::Left)) {
            for (int k = 0; k < GRID; ++k)
                m_rod_order[static_cast<std::size_t>(k)] =
                    static_cast<std::uint16_t>(edge == Edge::Right ? k : SHEET_CELLS - k);
            m_settings.rod = {std::span(m_rod_order),
                0.F,
                0.F,
                static_cast<float>(24.0 / 560.0),
                0.116F,
                static_cast<float>(3.0 / 840.0),
                static_cast<float>(edge == Edge::Right ? 1 : -1)};
            m_rod_active = true;
            m_solver.pin(m_grip_vertex);
        }
        if (kind == Transition::Close) {
            for (int i = 0; i < GRID; ++i) {
                const std::size_t v = index(i, 0);
                auto &hook = m_hooks[static_cast<std::size_t>(i)];
                if (std::abs(start[v].y) < 0.03 && std::abs(start[v].z) < 0.05) {
                    hook.hooked = true;
                    hook.hold = to_point(start[v]);
                    hook.hold_velocity = {
                        static_cast<float>(velocity[v].x), static_cast<float>(velocity[v].y), 0.F};
                    m_solver.pin(v);
                }
            }
            m_solver.pin(m_grip_vertex);
        }
    }

    void TransitionStepper::hook(int column, double time, double seconds) noexcept {
        auto &hook = m_hooks[static_cast<std::size_t>(column)];
        if (hook.hooked || hook.released) return;
        hook.hooked = true;
        hook.from = m_solver.positions()[index(column, 0)];
        hook.start = time;
        hook.seconds = seconds;
        m_solver.pin(index(column, 0));
    }

    void TransitionStepper::release(int column, cloth::Point kick, int depth) noexcept {
        auto &hook = m_hooks[static_cast<std::size_t>(column)];
        if (!hook.hooked || hook.released) return;
        hook.hooked = false;
        hook.released = true;
        hook.start = -1;
        m_solver.free(index(column, 0));
        const auto velocities = m_solver.velocities();
        for (int j = 0; j <= depth; ++j) {
            const double scale = std::pow(1.0 - static_cast<double>(j) / (depth + 1), 2);
            velocities[index(column, j)] += kick * static_cast<float>(scale);
        }
    }

    void TransitionStepper::drive_vertex(std::size_t vertex, cloth::Point target) noexcept {
        m_solver.velocities()[vertex] =
            (target - m_solver.positions()[vertex]) / cloth::Solver::K_TICK;
    }

    cloth::Point TransitionStepper::grip_target(double time) const noexcept {
        const cloth::Point start = m_grip_start;
        if (m_kind == Transition::Open) {
            const double u = std::min(time / 0.56, 1.0);
            const double ease = 1.0 - (1.0 - u) * (1.0 - u);
            const cloth::Point rest = to_point(m_rest[m_grip_vertex]);
            return {start.x + (rest.x - start.x) * static_cast<float>(ease),
                start.y + (rest.y - start.y) * static_cast<float>(ease),
                start.z + (rest.z - start.z) * static_cast<float>(ease)};
        }
        const double inh = time * std::pow(1.0 - time / m_length, 2);
        const float inhX = m_top_velocity.x * static_cast<float>(inh);
        const float inhY = m_top_velocity.y * static_cast<float>(inh);
        if (m_edge == Edge::Top) {
            const double uValue = std::max(0.0, (time - 0.14) / (0.9 - 0.14));
            const double exit = m_gap + 1.5 + 60.0 / 560.0;
            return {start.x + inhX +
                        static_cast<float>((30.0 / 840.0) * std::sin(std::numbers::pi *
                                                                     std::min(1.4 * uValue, 1.0))),
                start.y + inhY + static_cast<float>(exit * uValue * uValue * (1.6 - 0.6 * uValue)),
                start.z + static_cast<float>((70.0 / 560.0) * std::min(3.0 * uValue, 1.0))};
        }
        if (m_edge == Edge::Right || m_edge == Edge::Left) {
            const double sign = m_edge == Edge::Right ? 1.0 : -1.0;
            const double uValue2 = std::max(0.0, (time - 0.16) / (0.9 - 0.16));
            const double exitValue = m_gap + 1.4;
            return {start.x + inhX +
                        static_cast<float>(
                            sign * exitValue * uValue2 * uValue2 * (1.6 - 0.6 * uValue2)),
                start.y + inhY +
                    static_cast<float>(
                        (60.0 / 560.0) * std::sin(std::numbers::pi * std::min(1.4 * uValue2, 1.0))),
                start.z + static_cast<float>((70.0 / 560.0) * std::min(3.0 * uValue2, 1.0))};
        }
        // Bottom
        const double tau = std::max(0.0, time - 0.12);
        const double uValue3 = std::min(tau / 0.55, 1.0);
        const double pull = 9000.0 / 560.0;
        return {start.x + inhX +
                    static_cast<float>((30.0 / 840.0) * std::sin(std::numbers::pi * uValue3)),
            start.y + inhY + static_cast<float>(-0.5 * pull * tau * tau),
            start.z + static_cast<float>((70.0 / 560.0) * std::min(3.0 * uValue3, 1.0))};
    }

    bool TransitionStepper::step(int frame) noexcept {
        const double time = (frame - 1) * STEP_SECONDS;
        const double progress = time / m_length;

        // Damping / tangent drag baselines.
        if (m_kind == Transition::Open) {
            if (m_edge == Edge::Top) {
                m_settings.damping = 0.6F;
                m_tangent_drag = 0.4F;
            } else if (m_edge == Edge::Right || m_edge == Edge::Left) {
                if (!m_arrived) {
                    m_settings.damping = 1.2F;
                    m_tangent_drag = 0.0F;
                } else {
                    m_settings.damping = 0.6F;
                    m_tangent_drag = 0.0F;
                }
            } else {  // Bottom
                m_settings.damping = m_hooked_any ? 0.6F : 0.0F;
                m_tangent_drag = 0.0F;
            }
            if (progress > 0.72)
                m_settings.damping =
                    static_cast<float>(0.6 + 30.0 * smoothstep(0.72, 1.0, progress));
        } else {
            m_settings.damping = 0.6F;
            m_tangent_drag = m_edge == Edge::Bottom ? 1.5F : 0.4F;
        }

        if (m_kind == Transition::Open && (m_edge == Edge::Right || m_edge == Edge::Left) &&
            !m_arrived && time >= 0.56) {
            m_arrived = true;
            m_rod_active = false;
            m_settings.rod.order = {};
            for (int i = 0; i < GRID; ++i) {
                if (i == m_grip_column) continue;
                const std::size_t v = index(i, 0);
                if (!m_solver.pinned(v)) m_solver.pin(v);
                auto &hook = m_hooks[static_cast<std::size_t>(i)];
                hook.hooked = true;
                hook.from = m_solver.positions()[v];
                hook.start = 0.56;
                hook.seconds = 0.22;
            }
        }

        if (m_kind == Transition::Open) {
            if (m_edge == Edge::Top) {
                for (int i = 0; i < GRID; ++i) {
                    const std::size_t vValue = index(i, 0);
                    if (!m_hooks[static_cast<std::size_t>(i)].hooked &&
                        m_solver.positions()[vValue].y <= 4.0 / 560.0)
                        hook(i, time, 0.04);
                }
            } else if (m_edge == Edge::Bottom) {
                for (int i = 0; i < GRID; ++i) {
                    const std::size_t vValue2 = index(i, 0);
                    if (!m_hooks[static_cast<std::size_t>(i)].hooked &&
                        m_solver.positions()[vValue2].y >= 0.0) {
                        hook(i, time, 0.03);
                        m_hooked_any = true;
                    }
                }
            }
        } else {  // Close releases
            if (m_edge == Edge::Top) {
                for (int i = 0; i < GRID; ++i) {
                    if (i == 28) continue;
                    if (time >= 0.02 + 0.2 * std::pow(1.0 - std::abs(i - 28) / MID, 1.4))
                        release(i, {0.F, 0.F, static_cast<float>(160.0 / 560.0)}, 0);
                }
            } else if (m_edge == Edge::Right) {
                for (int i = 0; i < SHEET_CELLS; ++i) {
                    if (time >= 0.02 + 0.22 * std::pow((55.0 - i) / 55.0, 1.4))
                        release(i, {0.F, 0.F, static_cast<float>(180.0 / 560.0)}, 0);
                }
            } else if (m_edge == Edge::Left) {
                for (int i = 1; i < GRID; ++i) {
                    if (time >= 0.02 + 0.22 * std::pow((i - 1) / 55.0, 1.4))
                        release(i, {0.F, 0.F, static_cast<float>(180.0 / 560.0)}, 0);
                }
            } else {  // Bottom
                for (int i = 0; i < GRID; ++i) {
                    if (time >= 0.02 + 0.2 * std::pow(1.0 - std::abs(i - 28) / MID, 1.4))
                        release(i, {0.F, 0.F, static_cast<float>(160.0 / 560.0)}, 0);
                }
            }
        }

        // Drive hooked / grip vertices.
        const auto positions = m_solver.positions();
        const auto velocities = m_solver.velocities();
        if (m_kind == Transition::Open && (m_edge == Edge::Right || m_edge == Edge::Left)) {
            drive_vertex(m_grip_vertex, grip_target(time));
            for (int i = 0; i < GRID; ++i) {
                if (i == m_grip_column) continue;
                const auto &hook = m_hooks[static_cast<std::size_t>(i)];
                if (hook.hooked && hook.start >= 0) {
                    const double k = smoothstep(0.0, 1.0, (time - hook.start) / hook.seconds);
                    const cloth::Point rest = to_point(m_rest[index(i, 0)]);
                    drive_vertex(index(i, 0),
                        {hook.from.x * static_cast<float>(1 - k) + rest.x * static_cast<float>(k),
                            hook.from.y * static_cast<float>(1 - k) +
                                rest.y * static_cast<float>(k),
                            hook.from.z * static_cast<float>(1 - k) +
                                rest.z * static_cast<float>(k)});
                }
            }
        } else {
            // Easing hooks (Open Top/Bottom) and Close hold rings.
            for (int i = 0; i < GRID; ++i) {
                const std::size_t vValue3 = index(i, 0);
                if (m_kind == Transition::Close && vValue3 == m_grip_vertex) continue;
                const auto &hook = m_hooks[static_cast<std::size_t>(i)];
                if (!hook.hooked) continue;
                if (m_kind == Transition::Open) {
                    if (hook.start >= 0) {
                        const double kValue =
                            smoothstep(0.0, 1.0, (time - hook.start) / hook.seconds);
                        const cloth::Point restValue = to_point(m_rest[vValue3]);
                        drive_vertex(vValue3,
                            {hook.from.x * static_cast<float>(1 - kValue) +
                                    restValue.x * static_cast<float>(kValue),
                                hook.from.y * static_cast<float>(1 - kValue) +
                                    restValue.y * static_cast<float>(kValue),
                                hook.from.z * static_cast<float>(1 - kValue) +
                                    restValue.z * static_cast<float>(kValue)});
                    }
                } else {
                    const double decay = 1.0 - time / m_length;
                    const double factor = time * decay * decay;
                    const auto &shared = m_top_velocity;
                    drive_vertex(vValue3,
                        {hook.hold.x + shared.x * static_cast<float>(factor),
                            hook.hold.y + shared.y * static_cast<float>(factor),
                            hook.hold.z});
                }
            }
            // Grip (all kinds except side Open handled above; Bottom grip is row 56).
            if (m_kind == Transition::Close && m_solver.pinned(m_grip_vertex))
                drive_vertex(m_grip_vertex, grip_target(time));
        }

        // Air drag + flutter gust on free vertices.
        for (int j = 0; j < GRID; ++j) {
            const double rowGust =
                m_drive.flutter > 0
                    ? std::sin(m_drive.freq_a * time + .8 * static_cast<double>(j) / SHEET_CELLS +
                               m_drive.phase_b)
                    : 0;
            const auto *gust = m_gust_columns.data();
            for (int i = 0; i < GRID; ++i) {
                const std::size_t vertex = index(i, j);
                if (m_solver.pinned(vertex)) {
                    ++gust;
                    continue;
                }
                auto &velocity = velocities[vertex];
                const auto tangentX = positions[index(std::min(i + 1, SHEET_CELLS), j)] -
                                      positions[index(std::max(i - 1, 0), j)];
                const auto tangentY = positions[index(i, std::min(j + 1, SHEET_CELLS))] -
                                      positions[index(i, std::max(j - 1, 0))];
                const auto crossValue = cloth::cross(tangentX, tangentY);
                const float square = cloth::length_squared(crossValue);
                const auto normal =
                    square > 0 ? crossValue / std::sqrt(square) : cloth::Point{0, 0, 1};
                const float vn = cloth::dot(velocity, normal);
                velocity -=
                    normal *
                    (vn * std::min(1.8F * std::abs(vn) * static_cast<float>(STEP_SECONDS), 0.6F));
                const cloth::Point tangentVelocity =
                    velocity - normal * cloth::dot(velocity, normal);
                velocity =
                    normal * cloth::dot(velocity, normal) +
                    tangentVelocity *
                        std::max(0.0F, 1.0F - m_tangent_drag * static_cast<float>(STEP_SECONDS));
                if (m_drive.flutter > 0) {
                    const double wave = *gust * rowGust;
                    velocity += normal * static_cast<float>(
                                             5 * m_drive.flutter * wave * STEP_SECONDS * normal.z *
                                             (cloth_inverse_mass(j) / CLOTH_INV_MASS));
                }
                ++gust;
            }
        }
        m_solver.step(m_settings);
        return true;
    }

    bool TransitionStepper::record(TransitionFrame &out) const noexcept {
        const double travel = m_gap + 3.0;
        const double positionLimit =
            16 + travel + GRAVITY * m_length * m_length + m_max_initial_speed * m_length;
        const double velocityLimit =
            50 + 8 * travel / m_length + 3 * GRAVITY * m_length + 1.5 * m_max_initial_speed;
        const auto bounded = [](cloth::Point p, double limit) {
            return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
                   std::abs(p.x) <= limit && std::abs(p.y) <= limit && std::abs(p.z) <= limit;
        };
        const auto positionsValue = m_solver.positions(), velocitiesValue = m_solver.velocities();
        for (std::size_t i = 0; i < positionsValue.size(); ++i) {
            if (!bounded(positionsValue[i], positionLimit) ||
                !bounded(velocitiesValue[i], velocityLimit))
                return false;
            out[i] = {positionsValue[i], velocitiesValue[i]};
        }
        return true;
    }

    bool TransitionStepper::outside(Box window, Box screen, Edge edge) const noexcept {
        const double scale = std::sqrt(window.w * window.h), focal = 3 * scale;
        for (const auto p : m_solver.positions()) {
            const double projection = focal / std::max(.25 * focal, focal - p.z * scale);
            const double xValue = window.x + window.w / 2 + p.x * window.w * projection;
            const double yValue =
                window.y + window.h / 2 + (-p.y * window.h - window.h / 2) * projection;
            if ((edge == Edge::Bottom && yValue <= screen.y + screen.h) ||
                (edge == Edge::Top && yValue >= screen.y) ||
                (edge == Edge::Left && xValue >= screen.x) ||
                (edge == Edge::Right && xValue <= screen.x + screen.w))
                return false;
        }
        return true;
    }

    void collect_obstacles(
        std::vector<Box> &out, std::span<const Box> obstacles, const Box &window, Edge edge) {
        std::vector<std::pair<double, Box>> nearest;
        for (const Box &obstacle : obstacles) {
            if (!valid_box(obstacle) ||
                (obstacle.x < window.x + window.w && obstacle.x + obstacle.w > window.x &&
                    obstacle.y < window.y + window.h && obstacle.y + obstacle.h > window.y)) {
                continue;
            }
            const bool overlapX =
                obstacle.x < window.x + window.w && obstacle.x + obstacle.w > window.x;
            const bool overlapY =
                obstacle.y < window.y + window.h && obstacle.y + obstacle.h > window.y;
            if ((edge == Edge::Bottom && overlapX && obstacle.y >= window.y + window.h) ||
                (edge == Edge::Top && overlapX && obstacle.y + obstacle.h <= window.y) ||
                (edge == Edge::Left && overlapY && obstacle.x + obstacle.w <= window.x) ||
                (edge == Edge::Right && overlapY && obstacle.x >= window.x + window.w)) {
                continue;
            }
            const double gapX = std::max(
                {window.x - obstacle.x - obstacle.w, obstacle.x - window.x - window.w, 0.0});
            const double gapY = std::max(
                {window.y - obstacle.y - obstacle.h, obstacle.y - window.y - window.h, 0.0});
            nearest.push_back({std::hypot(gapX, gapY),
                {.x = (obstacle.x - window.x - (window.w / 2)) / window.w,
                    .y = -(obstacle.y + obstacle.h - window.y) / window.h,
                    .w = obstacle.w / window.w,
                    .h = obstacle.h / window.h}});
        }
        std::ranges::stable_sort(
            nearest, [](const auto &left, const auto &right) { return left.first < right.first; });
        for (const auto &obstacle : std::span(nearest).first(
                 std::min(nearest.size(), static_cast<std::size_t>(MAX_OBSTACLES)))) {
            out.push_back(obstacle.second);
        }
    }

    void sample_transition(std::span<const TransitionFrame> published,
        double time,
        SheetGrid &positions,
        SheetGrid &velocities) noexcept {
        const int count = static_cast<int>(published.size());
        const double framePos =
            std::clamp(time / STEP_SECONDS, 0.0, static_cast<double>(count - 1));
        const int frameBefore = std::min(static_cast<int>(framePos), count - 2);
        sample_transition(published[static_cast<std::size_t>(frameBefore)],
            published[static_cast<std::size_t>(frameBefore + 1)],
            time - frameBefore * STEP_SECONDS,
            positions,
            velocities);
    }

    void sample_transition(const TransitionFrame &before,
        const TransitionFrame &after,
        double time,
        SheetGrid &positions,
        SheetGrid &velocities) noexcept {
        const double framePos = std::clamp(time / STEP_SECONDS, 0.0, 1.0);
        constexpr int frameBefore = 0;
        const double f = framePos - frameBefore, f2 = f * f, f3 = f2 * f;
        const double h00 = 2 * f3 - 3 * f2 + 1, h10 = f3 - 2 * f2 + f;
        const double h01 = -2 * f3 + 3 * f2, h11 = f3 - f2;
        const double d00 = (6 * f2 - 6 * f) / STEP_SECONDS, d10 = 3 * f2 - 4 * f + 1;
        const double d01 = (-6 * f2 + 6 * f) / STEP_SECONDS, d11 = 3 * f2 - 2 * f;
        const double extra = std::clamp(time - STEP_SECONDS, 0.0, STEP_SECONDS);
        for (std::size_t i = 0; i < positions.size(); ++i) {
            const auto &a = before[i], &b = after[i];
            const Vec3 pa{a.position.x, a.position.y, a.position.z};
            const Vec3 va{a.velocity.x, a.velocity.y, a.velocity.z};
            const Vec3 pb{b.position.x, b.position.y, b.position.z};
            const Vec3 vb{b.velocity.x, b.velocity.y, b.velocity.z};
            if (i < GRID) {
                positions[i] = lerp(pa, pb, f);
                velocities[i] = lerp(va, vb, f);
                continue;
            }
            positions[i] = add(add(mul(pa, h00), mul(va, h10 * STEP_SECONDS)),
                add(mul(pb, h01), mul(vb, h11 * STEP_SECONDS)));
            velocities[i] = add(add(mul(pa, d00), mul(va, d10)), add(mul(pb, d01), mul(vb, d11)));

            positions[i] = add(positions[i], mul(velocities[i], extra));
        }
    }

    void settle_open(
        SheetGrid &positions, SheetGrid &velocities, double time, double length) noexcept {
        constexpr double from = .72;
        const double blend = smoothstep(from, 1, time / length);
        const double progress = std::clamp((time / length - from) / (1 - from), 0.0, 1.0);
        const double rate = 6 * progress * (1 - progress) / (1 - from) / length;
        const auto &rest = rest_grid();
        for (std::size_t i = 0; i < positions.size(); ++i) {
            velocities[i] =
                add(mul(velocities[i], 1 - blend), mul(sub(rest[i], positions[i]), rate));
            positions[i] = lerp(positions[i], rest[i], blend);
        }
    }

    double transition_opacity(Transition kind,
        double time,
        double length,
        double initial_opacity,
        int outside_frame) noexcept {
        if (kind == Transition::Open) return 1.0;
        const double start = std::min(outside_frame * STEP_SECONDS, 0.8 * length);
        return initial_opacity *
               (1 - smoothstep(start, std::max(start + STEP_SECONDS, length), time));
    }
}  // namespace hyprimate::cloth_detail
