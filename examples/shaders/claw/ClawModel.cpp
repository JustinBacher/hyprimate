#include <algorithm>
#include <cmath>
#include <limits>

#include "ClawModel.hpp"

namespace claw {
    namespace {
        constexpr double PI = 3.14159265358979323846;
        double clamp(double x, double lo, double hi) {
            return std::max(lo, std::min(hi, x));
        }
        double mix(double a, double b, double t) {
            return a + (b - a) * t;
        }
        double smooth(double a, double b, double x) {
            double t = clamp((x - a) / (b - a), 0, 1);
            return t * t * (3 - 2 * t);
        }
        template <class V>
        V add(V a, V b) {
            return {a.x + b.x, a.y + b.y, a.z + b.z};
        }
        template <class V>
        V sub(V a, V b) {
            return {a.x - b.x, a.y - b.y, a.z - b.z};
        }
        template <class V>
        V mul(V a, double s) {
            return {a.x * s, a.y * s, a.z * s};
        }
        template <class V>
        double dot(V a, V b) {
            return a.x * b.x + a.y * b.y + a.z * b.z;
        }
        template <class V>
        V cross(V a, V b) {
            return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
        }
        template <class V>
        double norm(V a) {
            return std::sqrt(dot(a, a));
        }
        template <class V>
        bool finite(V a) {
            return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z);
        }
        bool valid_box(Box b) {
            return std::isfinite(b.x) && std::isfinite(b.y) && std::isfinite(b.w) &&
                   std::isfinite(b.h) && b.w > 0 && b.h > 0 && std::isfinite(b.x + b.w) &&
                   std::isfinite(b.y + b.h);
        }
        struct Random {
            uint64_t state;
            uint64_t next() {
                uint64_t z = (state += UINT64_C(0x9E3779B97F4A7C15));
                z = (z ^ (z >> 30)) * UINT64_C(0xBF58476D1CE4E5B9);
                z = (z ^ (z >> 27)) * UINT64_C(0x94D049BB133111EB);
                return z ^ (z >> 31);
            }
            double uniform() {
                return (next() >> 11) * 0x1.0p-53;
            }
        };
    }  // namespace

    ClawModel::Vec ClawModel::rotate(Quat q, Vec v) {
        Vec u{q.x, q.y, q.z};
        return add(v, add(mul(cross(u, v), 2 * q.w), mul(cross(u, cross(u, v)), 2)));
    }

    bool ClawModel::start(
        Box capture, Box screen, double duration, const ClawParams &p, uint64_t seed) {
        m_started = false;
        if (!valid_box(capture) || !valid_box(screen) || !std::isfinite(duration) ||
            !std::isfinite(p.air) || !std::isfinite(p.curl) || !std::isfinite(p.fling) ||
            !std::isfinite(p.gash_width) || !std::isfinite(p.gravity) || !std::isfinite(p.hang) ||
            !std::isfinite(p.spin))
            return false;
        m_time_value2 = m_done_value2 = 0;
        m_width = capture.w;
        m_height = capture.h;
        m_screen_value2 = {screen.x - capture.x, screen.y - capture.y, screen.w, screen.h};
        if (!valid_box(m_screen_value2)) return false;
        m_duration_value2 = duration > 0 ? duration : 2.2;
        m_scale_value2 = clamp(m_duration_value2 / 2.2, 0.35, 1);
        m_params_value2 = p;
        viewx = m_screen_value2.x + 0.5 * m_screen_value2.w;
        viewy = m_screen_value2.y + 0.5 * m_screen_value2.h;
        m_focal = 1.6 * std::max(m_screen_value2.w, m_screen_value2.h);
        if (!std::isfinite(m_focal) || !std::isfinite(viewx) || !std::isfinite(viewy)) return false;
        Random rng{seed};
        auto r = [&]() { return rng.uniform(); };
        if (p.swipes == 0) {
            double v = r();
            swipe_count = v < 0.2 ? 1 : v < 0.7 ? 2 : 3;
        } else
            swipe_count = std::max(1, std::min(3, p.swipes));
        talon_count = std::max(2, std::min(4, p.talons));
        m_piece_count = 1;
        for (int s = 0; s < swipe_count; ++s) m_piece_count *= talon_count + 1;
        std::fill_n(m_pieces, m_piece_count, Piece{});
        m_salt = static_cast<double>(rng.next() & 0xffff);
        const double minDim = std::min(m_width, m_height);
        double first_angle = 0;
        for (int s = 0; s < swipe_count; ++s) {
            Swipe &sw = m_swipes[s];
            double a = 0;
            if (s == 0) {
                a = mix(32, 58, r()) * PI / 180;
                if (r() < 0.5) a = PI - a;
                first_angle = a;
            } else if (s == 1)
                a = PI - first_angle + mix(-12, 12, r()) * PI / 180;
            else {
                a = mix(8, 22, r()) * PI / 180;
                if (r() < 0.5) a = PI - a;
            }
            sw.dx = std::cos(a);
            sw.dy = std::sin(a);
            sw.cx = m_width * (0.5 + (r() - 0.5) * 0.36);
            sw.cy = m_height * (0.5 + (r() - 0.5) * 0.30);
            double umin = std::numeric_limits<double>::infinity(), umax = -umin;
            for (int i = 0; i < 4; ++i) {
                double u = ((i & 1 ? m_width : 0) - sw.cx) * sw.dx +
                           ((i & 2 ? m_height : 0) - sw.cy) * sw.dy;
                umin = std::min(umin, u);
                umax = std::max(umax, u);
            }
            sw.half = std::max(0.5 * (umax - umin), 1.0);
            double spacing = clamp(minDim * mix(0.09, 0.14, r()), 18, 120);
            double bow = minDim * mix(0.02, 0.08, r());
            bow *= r() < 0.5 ? -1 : 1;
            sw.curvature = bow / (sw.half * sw.half);
            sw.fan = (r() - 0.5) * 0.3;
            // Multi-swipe cuts overlap slightly so the last swipe doesn't delay the whole fall.
            sw.start = s == 0 ? 0.04 * m_scale_value2
                              : m_swipes[s - 1].start + (0.065 + 0.05 * r()) * m_scale_value2;
            sw.duration = (0.075 + 0.035 * r()) * m_scale_value2;
            for (int k = 0; k < talon_count; ++k) {
                double c = 0.5 * (talon_count - 1);
                sw.offset[k] = (k - c) * spacing + (r() - 0.5) * 0.2 * spacing;
                sw.entry[k] = mix(umin, umax, mix(0.04, 0.20, r()));
                sw.exit[k] = mix(umin, umax, mix(0.80, 0.97, r()));
                sw.width[k] =
                    0.5 * p.gash_width * mix(1.0, 0.72, std::abs(k - c) / c) * mix(0.9, 1.1, r());
            }
            m_done_value2 = std::max(m_done_value2, sw.start + sw.duration);
        }
        m_done_value2 += 0.03 * m_scale_value2;
        const double dx = m_width / 96, dy = m_height / 96, cellArea = dx * dy;
        if (!std::isfinite(cellArea) || cellArea <= 0) return false;
        for (int y = 0; y < 96; ++y)
            for (int x = 0; x < 96; ++x) {
                double px = (x + 0.5) * dx, py = (y + 0.5) * dy;
                int id = 0, factor = 1;
                for (int s = 0; s < swipe_count; ++s) {
                    const Swipe &sw = m_swipes[s];
                    double qx = px - sw.cx, qy = py - sw.cy;
                    double u = qx * sw.dx + qy * sw.dy, v = -qx * sw.dy + qy * sw.dx;
                    int band = 0;
                    for (int k = 0; k < talon_count; ++k) {
                        double curve =
                            sw.curvature * u * u + sw.offset[k] * (1 + sw.fan * u / sw.half);
                        if (v > curve) ++band;
                    }
                    id += factor * band;
                    factor *= talon_count + 1;
                }
                Piece &piece = m_pieces[id];
                if (!piece.samples) {
                    piece.minx = piece.maxx = px;
                    piece.miny = piece.maxy = py;
                    piece.top_sum = px;
                    piece.top_count = 1;
                } else {
                    piece.minx = std::min(piece.minx, px);
                    piece.maxx = std::max(piece.maxx, px);
                    piece.maxy = py;
                    if (py == piece.miny) {
                        piece.top_sum += px;
                        ++piece.top_count;
                    }
                }
                ++piece.samples;
                piece.sx += px;
                piece.sy += py;
                piece.sxx += px * px;
                piece.syy += py * py;
                piece.sxy += px * py;
            }
        for (int id = 0; id < m_piece_count; ++id) {
            Piece &piece = m_pieces[id];
            if (piece.samples) {
                double area = piece.samples * cellArea;
                piece.cx = piece.sx / piece.samples;
                piece.cy = piece.sy / piece.samples;
                double xx = piece.sxx * cellArea - area * piece.cx * piece.cx + area * dx * dx / 12;
                double yy = piece.syy * cellArea - area * piece.cy * piece.cy + area * dy * dy / 12;
                double xy = piece.sxy * cellArea - area * piece.cx * piece.cy;
                piece.length = std::sqrt(area);
                piece.ixx = yy / area + 0.01 * area;
                piece.iyy = xx / area + 0.01 * area;
                piece.ixy = -xy / area;
                piece.izz = piece.ixx + piece.iyy;
                double phi = 0.5 * std::atan2(2 * xy, xx - yy);
                piece.axisx = std::cos(phi);
                piece.axisy = std::sin(phi);
                piece.anchorx = piece.top_sum / piece.top_count;
                piece.anchory = piece.miny;
                piece.minx = clamp(piece.minx - 0.5 * dx - 4, 0, m_width);
                piece.maxx = clamp(piece.maxx + 0.5 * dx + 4, 0, m_width);
                piece.miny = clamp(piece.miny - 0.5 * dy - 4, 0, m_height);
                piece.maxy = clamp(piece.maxy + 0.5 * dy + 4, 0, m_height);
            } else {
                piece.cx = m_width * 0.5;
                piece.cy = m_height * 0.5;
                piece.anchorx = piece.cx;
                piece.anchory = piece.cy;
                piece.length = 1;
            }
            piece.position = {piece.cx, piece.cy, 0};
            piece.release = m_done_value2 +
                            (0.02 + 0.10 * r() + 0.12 * (1 - piece.cy / m_height)) * m_scale_value2;
            bool hanging =
                r() < p.hang && std::hypot(piece.cx - piece.anchorx, piece.cy - piece.anchory) >= 2;
            piece.hang = hanging ? (0.10 + 0.30 * r()) * m_scale_value2 : 0;
            piece.theta_dot = (r() - 0.5) * 0.8;
            piece.kn = p.air * 0.0015 * (0.8 + 0.4 * r());
            piece.kt = 0.05 * piece.kn;
            piece.cp = 0.2 * (0.8 + 0.4 * r());
            double beta = 2 * PI * r(), tilt = p.spin * (0.4 + 1.6 * r());
            piece.kick = {std::cos(beta) * tilt, std::sin(beta) * tilt, 0};
            double sign = r() < 0.5 ? -1 : 1;
            piece.kick.z = p.spin * sign * (0.2 + 1.2 * r()) * clamp(120 / piece.length, 0.5, 2);
            double speed = p.fling * (50 + 150 * r());
            double angle = (r() - 0.5) * 0.9;
            const Swipe &last = m_swipes[swipe_count - 1];
            double cs = std::cos(angle), sn = std::sin(angle), factor = piece.hang > 0 ? 0.35 : 1;
            piece.fling = {factor * speed * (last.dx * cs - last.dy * sn),
                factor * speed * (last.dx * sn + last.dy * cs),
                p.fling * (-60 + 120 * r())};
        }
        m_started = true;
        return true;
    }

    bool ClawModel::projected_bounds(const Piece &p, Box &bounds) const {
        double lo_x = std::numeric_limits<double>::infinity(), lo_y = lo_x, hi_x = -lo_x,
               hi_y = -lo_x;
        for (int i = 0; i < 4; ++i) {
            double x = (i & 1 ? p.maxx : p.minx) - p.cx, y = (i & 2 ? p.maxy : p.miny) - p.cy;
            double d = x * p.axisx + y * p.axisy;
            Vec world = add(p.position, rotate(p.rotation, Vec{x, y, 0.5 * p.bend * d * d}));
            double denom = m_focal + world.z;
            if (!finite(world) || !std::isfinite(denom) || denom <= 1e-6 * m_focal) return false;
            double sx = viewx + (world.x - viewx) * m_focal / denom,
                   sy = viewy + (world.y - viewy) * m_focal / denom;
            if (!std::isfinite(sx) || !std::isfinite(sy)) return false;
            lo_x = std::min(lo_x, sx);
            lo_y = std::min(lo_y, sy);
            hi_x = std::max(hi_x, sx);
            hi_y = std::max(hi_y, sy);
        }
        bounds = {lo_x, lo_y, hi_x - lo_x, hi_y - lo_y};
        return std::isfinite(bounds.w) && std::isfinite(bounds.h);
    }

    double ClawModel::alpha() const {
        return 1 - smooth(m_duration_value2 - std::min(0.35, 0.25 * m_duration_value2),
                       m_duration_value2,
                       m_time_value2);
    }
    float ClawModel::progress() const {
        return m_started ? static_cast<float>(clamp(m_time_value2 / m_duration_value2, 0, 1)) : 0;
    }
    bool ClawModel::complete() const {
        if (!m_started) return false;
        if (m_time_value2 >= m_duration_value2) return true;
        if (m_time_value2 <= m_done_value2) return false;
        for (int i = 0; i < m_piece_count; ++i)
            if (!m_pieces[i].gone) return false;
        return true;
    }

    void ClawModel::advance(double dt) {
        if (!m_started || !std::isfinite(dt)) return;
        dt = clamp(dt, 0, 0.05);
        int steps = static_cast<int>(std::ceil(dt * 240));
        if (!steps) return;
        double h = dt / steps, base = m_time_value2;
        for (int step = 0; step < steps; ++step) {
            double begin = base + step * h, end = base + (step + 1) * h;
            for (int i = 0; i < m_piece_count; ++i) {
                Piece &p = m_pieces[i];
                if (p.gone) continue;
                if (!p.samples) {
                    if (end >= p.release + 0.1 * m_scale_value2) p.gone = true;
                    continue;
                }
                if (end <= p.release) continue;
                double cursor = std::max(begin, p.release);
                double hang_end = p.release + p.hang;
                if (!p.free && cursor < hang_end) {
                    double h_hang = std::min(end, hang_end) - cursor;
                    double rx = p.cx - p.anchorx, ry = p.cy - p.anchory;
                    double cs = std::cos(p.theta), sn = std::sin(p.theta);
                    double x = cs * rx - sn * ry;
                    p.theta_dot += (m_params_value2.gravity * x / (rx * rx + ry * ry + p.izz) -
                                       0.8 * p.theta_dot) *
                                   h_hang;
                    p.theta += p.theta_dot * h_hang;
                    cs = std::cos(p.theta);
                    sn = std::sin(p.theta);
                    p.position = {p.anchorx + cs * rx - sn * ry, p.anchory + sn * rx + cs * ry, 0};
                    p.rotation = {0, 0, std::sin(p.theta * 0.5), std::cos(p.theta * 0.5)};
                    cursor += h_hang;
                }
                if (!p.free && cursor >= hang_end) {
                    p.free = true;
                    p.velocity = p.fling;
                    p.kick.z += p.hang > 0 ? p.theta_dot : 0;
                    if (p.hang > 0)
                        p.velocity = add(p.velocity,
                            Vec{-p.theta_dot * (p.position.y - p.anchory),
                                p.theta_dot * (p.position.x - p.anchorx),
                                0});
                }
                double hf = end - cursor;
                if (p.free && hf > 0) {
                    Vec n = rotate(p.rotation, Vec{0, 0, 1});
                    double vn = dot(p.velocity, n);
                    Vec fn = mul(n, -p.kn * std::abs(vn) * vn), vt = sub(p.velocity, mul(n, vn));
                    Vec acceleration =
                        add(Vec{0, m_params_value2.gravity, 0}, add(fn, mul(vt, -p.kt * norm(vt))));
                    double e = p.position.z - clamp(p.position.z, -0.2 * m_focal, 0.2 * m_focal);
                    acceleration.z += -30 * e - (e != 0 ? 2 * p.velocity.z : 0);
                    Vec rcp = mul(vt, p.cp * p.length / std::max(norm(p.velocity), 1.0));
                    Vec torque = cross(rcp, fn);
                    Quat inv{-p.rotation.x, -p.rotation.y, -p.rotation.z, p.rotation.w};
                    Vec omega_body = rotate(inv, p.kick);
                    Vec iw_body{p.ixx * omega_body.x + p.ixy * omega_body.y,
                        p.ixy * omega_body.x + p.iyy * omega_body.y,
                        p.izz * omega_body.z};
                    Vec rhs = rotate(inv, sub(torque, cross(p.kick, rotate(p.rotation, iw_body))));
                    double det = p.ixx * p.iyy - p.ixy * p.ixy;
                    if (!(det > 0) || !(p.izz > 0) || !std::isfinite(det)) {
                        p.gone = true;
                        continue;
                    }
                    Vec ab{(p.iyy * rhs.x - p.ixy * rhs.y) / det,
                        (p.ixx * rhs.y - p.ixy * rhs.x) / det,
                        rhs.z / p.izz};
                    Vec angular = sub(rotate(p.rotation, ab),
                        mul(p.kick,
                            0.3 * m_params_value2.air + 0.02 * m_params_value2.air * norm(p.kick)));
                    p.velocity = add(p.velocity, mul(acceleration, hf));
                    p.position = add(p.position, mul(p.velocity, hf));
                    p.kick = add(p.kick, mul(angular, hf));
                    double speed = norm(p.kick);
                    if (speed > 30) p.kick = mul(p.kick, 30 / speed);
                    Quat q = p.rotation;
                    Vec w = p.kick;
                    p.rotation.x += 0.5 * hf * (w.x * q.w + w.y * q.z - w.z * q.y);
                    p.rotation.y += 0.5 * hf * (-w.x * q.z + w.y * q.w + w.z * q.x);
                    p.rotation.z += 0.5 * hf * (w.x * q.y - w.y * q.x + w.z * q.w);
                    p.rotation.w += 0.5 * hf * (-w.x * q.x - w.y * q.y - w.z * q.z);
                    double qn =
                        std::sqrt(p.rotation.x * p.rotation.x + p.rotation.y * p.rotation.y +
                                  p.rotation.z * p.rotation.z + p.rotation.w * p.rotation.w);
                    if (!(qn > 0) || !std::isfinite(qn)) {
                        p.gone = true;
                        continue;
                    }
                    p.rotation.x /= qn;
                    p.rotation.y /= qn;
                    p.rotation.z /= qn;
                    p.rotation.w /= qn;
                    double target =
                        -(vn > 0     ? 1
                            : vn < 0 ? -1
                                     : 0) *
                        m_params_value2.curl *
                        std::min(1.0, p.kn * vn * vn / std::max(m_params_value2.gravity, 100.0)) *
                        1.5 / p.length;
                    p.bend += (target - p.bend) * std::min(1.0, 6 * hf);
                }
                if (!finite(p.position) || !finite(p.velocity) || !finite(p.kick) ||
                    !std::isfinite(p.theta) || !std::isfinite(p.theta_dot) ||
                    !std::isfinite(p.bend)) {
                    p.gone = true;
                    continue;
                }
                if (p.free) {
                    Box b;
                    if (!projected_bounds(p, b) || b.x + b.w < m_screen_value2.x ||
                        b.y + b.h < m_screen_value2.y ||
                        b.x > m_screen_value2.x + m_screen_value2.w ||
                        b.y > m_screen_value2.y + m_screen_value2.h)
                        p.gone = true;
                }
            }
        }
        m_time_value2 = base + dt;
        if (alpha() <= 0)
            for (int i = 0; i < m_piece_count; ++i) m_pieces[i].gone = true;
    }

    void ClawModel::emit(Emission &out) const {
        out.count = 0;
        out.cuts.fill(0);
        if (!m_started) {
            out.bounds = {};
            return;
        }
        auto &c = out.cuts;
        c[0] = static_cast<float>(swipe_count);
        c[1] = static_cast<float>(talon_count);
        c[2] = static_cast<float>(m_time_value2);
        c[3] = static_cast<float>(m_salt);
        c[4] = static_cast<float>(viewx);
        c[5] = static_cast<float>(viewy);
        c[6] = static_cast<float>(m_focal);
        for (int s = 0; s < swipe_count; ++s) {
            const Swipe &sw = m_swipes[s];
            c[8 + 4 * s] = static_cast<float>(sw.cx);
            c[9 + 4 * s] = static_cast<float>(sw.cy);
            c[10 + 4 * s] = static_cast<float>(sw.dx);
            c[11 + 4 * s] = static_cast<float>(sw.dy);
            c[20 + 4 * s] = static_cast<float>(sw.curvature);
            c[21 + 4 * s] = static_cast<float>(sw.fan);
            c[22 + 4 * s] = static_cast<float>(sw.half);
            c[32 + 4 * s] = static_cast<float>(sw.start);
            c[33 + 4 * s] = static_cast<float>(sw.duration);
            for (int k = 0; k < talon_count; ++k) {
                c[44 + 4 * s + k] = static_cast<float>(sw.offset[k]);
                c[56 + 4 * s + k] = static_cast<float>(sw.entry[k]);
                c[68 + 4 * s + k] = static_cast<float>(sw.exit[k]);
                c[80 + 4 * s + k] = static_cast<float>(sw.width[k]);
            }
        }
        double a = alpha();
        bool rest = false;
        int order[128], count = 0;
        for (int id = 0; id < m_piece_count; ++id) {
            const Piece &p = m_pieces[id];
            double ra =
                m_time_value2 < p.release
                    ? a
                    : (!p.samples && !p.gone ? a * (1 - smooth(p.release,
                                                            p.release + 0.1 * m_scale_value2,
                                                            m_time_value2))
                                             : 0);
            c[92 + id] = static_cast<float>(ra);
            rest = rest || ra > 0;
            if (p.samples && !p.gone && m_time_value2 >= p.release) {
                int j = count;
                while (j > 0 && (m_pieces[order[j - 1]].position.z < p.position.z ||
                                    (m_pieces[order[j - 1]].position.z == p.position.z &&
                                        order[j - 1] > id))) {
                    order[j] = order[j - 1];
                    --j;
                }
                order[j] = id;
                ++count;
            }
        }
        double lx = rest ? 0 : std::numeric_limits<double>::infinity(),
               ly = rest ? 0 : std::numeric_limits<double>::infinity();
        double hx = rest ? m_width : -std::numeric_limits<double>::infinity(),
               hy = rest ? m_height : -std::numeric_limits<double>::infinity();
        for (int j = 0; j < count; ++j) {
            int id = order[j];
            const Piece &p = m_pieces[id];
            Box b;
            if (!projected_bounds(p, b)) continue;
            double radius = 0.5 * std::hypot(p.maxx - p.minx, p.maxy - p.miny);
            double extra = 6 + 0.5 * std::abs(p.bend) * radius * radius;
            if (!std::isfinite(extra)) continue;
            lx = std::min(lx, b.x - extra);
            ly = std::min(ly, b.y - extra);
            hx = std::max(hx, b.x + b.w + extra);
            hy = std::max(hy, b.y + b.h + extra);
            double moving = smooth(0,
                1,
                norm(sub(p.position, Vec{p.cx, p.cy, 0})) +
                    2 * std::acos(std::min(1.0, std::abs(p.rotation.w))) * radius +
                    0.5 * std::abs(p.bend) * radius * radius);
            float *dst = out.shreds.data() + 20 * out.count++;
            double values[20] = {p.minx,
                p.miny,
                p.maxx,
                p.maxy,
                p.cx,
                p.cy,
                static_cast<double>(id),
                moving,
                p.position.x,
                p.position.y,
                p.position.z,
                a,
                p.rotation.x,
                p.rotation.y,
                p.rotation.z,
                p.rotation.w,
                p.bend,
                p.axisx,
                p.axisy,
                0};
            for (int k = 0; k < 20; ++k) dst[k] = static_cast<float>(values[k]);
        }
        lx = std::max(lx, m_screen_value2.x);
        ly = std::max(ly, m_screen_value2.y);
        hx = std::min(hx, m_screen_value2.x + m_screen_value2.w);
        hy = std::min(hy, m_screen_value2.y + m_screen_value2.h);
        if (!(hx > lx && hy > ly) || !std::isfinite(lx) || !std::isfinite(ly) ||
            !std::isfinite(hx) || !std::isfinite(hy)) {
            out.bounds = {m_screen_value2.x, m_screen_value2.y, 1, 1};
            out.count = 0;
        } else
            out.bounds = {lx, ly, hx - lx, hy - ly};
    }
}  // namespace claw
