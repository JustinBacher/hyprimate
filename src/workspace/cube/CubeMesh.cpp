#include <algorithm>
#include <cmath>
#include <numbers>

#include "CubeMesh.hpp"

namespace hyprimate::workspace::cube::detail {
    namespace {

        struct Point2 {
            double x;
            double z;
        };

        struct CameraPoint {
            double x;
            double y;
            double depth;
        };

        class Projection {
          public:
            Projection(double focal_length, double half_height, Direction direction)
                : m_x(focal_length * (direction == Direction::Forward ? 1.0 : -1.0)),
                  m_y(-focal_length / half_height) {
            }  // Visual top is framebuffer row 0.

            Clip operator()(const CameraPoint &point) const {
                return {static_cast<GLfloat>(m_x * point.x),
                    static_cast<GLfloat>(m_y * point.y),
                    static_cast<GLfloat>(point.depth)};
            }

          private:
            double m_x;
            double m_y;
        };

        struct Angle {
            double sine;
            double cosine;
        };

        Angle angle(double radians) {
            return {std::sin(radians), std::cos(radians)};
        }

        // Work from the nearer endpoint, maintaining exact head-on poses and avoiding
        // cancellation in the room's quintic when approaching its destination.
        Angle quarter_turn(double amount, double progress) {
            const auto rotation = angle(amount * std::numbers::pi / 2.0);
            return progress <= 0.5 ? rotation : Angle{rotation.cosine, rotation.sine};
        }

        constexpr std::array<Point2, 4> SOLID_CORNERS{{{1, 1}, {1, -1}, {-1, -1}, {-1, 1}}};
        constexpr double SIN_PI_8 = 0.38268343236508977;
        constexpr double COS_PI_8 = 0.92387953251128676;
        constexpr double DIAGONAL = std::numbers::sqrt2 / 2.0;
        // Unit directions every pi/8. Exact compass axes weld the quarter arcs to the flats.
        constexpr std::array<Point2, 16> ARC{{{0, 1},
            {SIN_PI_8, COS_PI_8},
            {DIAGONAL, DIAGONAL},
            {COS_PI_8, SIN_PI_8},
            {1, 0},
            {COS_PI_8, -SIN_PI_8},
            {DIAGONAL, -DIAGONAL},
            {SIN_PI_8, -COS_PI_8},
            {0, -1},
            {-SIN_PI_8, -COS_PI_8},
            {-DIAGONAL, -DIAGONAL},
            {-COS_PI_8, -SIN_PI_8},
            {-1, 0},
            {-COS_PI_8, SIN_PI_8},
            {-DIAGONAL, DIAGONAL},
            {-SIN_PI_8, COS_PI_8}}};
        constexpr double SOLID_FOCAL = 3.4;

        Point2 solid_stop(std::size_t index, double radius) {
            const Point2 corner = SOLID_CORNERS[index / 5];
            const Point2 outward = ARC[(index - (index / 5)) % ARC.size()];
            return {(corner.x * (1.0 - radius)) + (radius * outward.x),
                (corner.z * (1.0 - radius)) + (radius * outward.z)};
        }

        class SolidCamera {
          public:
            SolidCamera(const Pose &pose, double edge_progress, double envelope)
                : m_yaw(quarter_turn(edge_progress, pose.progress)),
                  m_pitch(angle(pose.tilt * envelope)) {
                double retreat = 1.42 * envelope;
                if (m_pitch.sine != 0.0) {
                    // Fit the unrounded silhouette before adding the level dolly.
                    for (const auto &corner : SOLID_CORNERS) {
                        for (const double height : {-pose.half_height, pose.half_height}) {
                            const auto turned = rotated(corner, height);
                            const double extent =
                                std::max(std::abs(turned.x), std::abs(turned.y) / pose.half_height);
                            retreat = std::max(
                                retreat, -turned.depth - 1.0 + (SOLID_FOCAL * (extent - 1.0)));
                        }
                    }
                }
                m_eye_distance = SOLID_FOCAL + 1.0 + retreat + (2.0 * pose.zoom * envelope);
            }

            [[nodiscard]] CameraPoint view(const Point2 &position, double height) const {
                auto point = rotated(position, height);
                point.depth += m_eye_distance;
                return point;
            }

            [[nodiscard]] Point2 eye_plan() const {
                const double toward = m_pitch.cosine * m_eye_distance;
                return {m_yaw.sine * toward, m_yaw.cosine * toward};
            }

            [[nodiscard]] double eye_height() const {
                return -m_pitch.sine * m_eye_distance;
            }
            [[nodiscard]] const Angle &yaw() const {
                return m_yaw;
            }

          private:
            [[nodiscard]] CameraPoint rotated(const Point2 &position, double height) const {
                const double across = (m_yaw.cosine * position.x) - (m_yaw.sine * position.z);
                const double toward = (m_yaw.sine * position.x) + (m_yaw.cosine * position.z);
                return {across,
                    (m_pitch.cosine * height) + (m_pitch.sine * toward),
                    (m_pitch.sine * height) - (m_pitch.cosine * toward)};
            }

            Angle m_yaw;
            Angle m_pitch;
            double m_eye_distance = 0;
        };

        class BevelLight {
          public:
            explicit BevelLight(double progress)
                : m_key(angle(
                      (progress * std::numbers::pi / 2.0) - (std::numbers::pi / 16.0) - 0.55)),
                  m_glint(angle(
                      (progress * std::numbers::pi / 2.0) - (std::numbers::pi / 16.0) - 0.26)) {
            }

            [[nodiscard]] Rgb shade(std::size_t index) const {
                const Point2 arcStart = ARC[(index - (index / 5)) % ARC.size()];
                const double key =
                    std::max(0.0, (arcStart.x * m_key.sine) + (arcStart.z * m_key.cosine));
                const double glint =
                    std::max(0.0, (arcStart.x * m_glint.sine) + (arcStart.z * m_glint.cosine));
                const double glinT2 = glint * glint;
                const double glinT4 = glinT2 * glinT2;
                const double glinT8 = glinT4 * glinT4;
                const double light = 0.15 + (0.19 * key) + (0.32 * glinT8 * glinT4 * glinT2);
                return {static_cast<GLfloat>(light * 0.86),
                    static_cast<GLfloat>(light * 0.95),
                    static_cast<GLfloat>(light)};
            }

          private:
            Angle m_key;
            Angle m_glint;
        };

        void solid(Mesh &mesh, const Pose &pose) {
            const double edgeProgress = std::min(pose.progress, 1.0 - pose.progress);
            const double envelope = std::sin(std::numbers::pi * edgeProgress);
            const SolidCamera camera(pose, edgeProgress, envelope);
            const Projection project(SOLID_FOCAL, pose.half_height, pose.direction);
            const double radius = 0.012 * envelope;
            std::array<Point2, STOPS> plan{};
            std::array<Clip, STOPS> top{};
            std::array<Clip, STOPS> bottom{};
            for (std::size_t i = 0; i < STOPS; ++i) {
                plan[i] = solid_stop(i, radius);
                top[i] = project(camera.view(plan[i], pose.half_height));
                bottom[i] = project(camera.view(plan[i], -pose.half_height));
            }

            if (envelope != 0.0) {
                mesh.sky();
            }
            const Point2 eye = camera.eye_plan();
            const BevelLight aluminium(pose.progress);
            for (std::size_t i = 0; i < STOPS; ++i) {
                const std::size_t next = (i + 1) % STOPS;
                const auto &left = plan[i];
                const auto &right = plan[next];
                // Outward normal of a clockwise section edge is (-dz, dx). The
                // visible faces of a convex opaque solid never overlap in projection.
                if ((right.x - left.x) * (eye.z - left.z) <=
                    (right.z - left.z) * (eye.x - left.x)) {
                    continue;
                }
                const Quad side{top[i], top[next], bottom[next], bottom[i]};
                if (i == 19) {
                    const auto LIGHT =
                        static_cast<GLfloat>(1.0 - (0.24 * (1.0 - camera.yaw().cosine)));
                    mesh.quad(side, Chart::Source, {LIGHT, LIGHT, LIGHT});
                } else if (i == 4) {
                    const auto LIGHT =
                        static_cast<GLfloat>(1.0 - (0.29 * (1.0 - camera.yaw().sine)));
                    mesh.quad(side, Chart::Destination, {LIGHT, LIGHT, LIGHT});
                } else {
                    mesh.quad(side, Chart::Paint, aluminium.shade(i));
                }
            }

            const double eyeY = camera.eye_height();
            if (std::abs(eyeY) > pose.half_height) {
                const bool crown = eyeY > 0;
                const auto &ring = crown ? top : bottom;
                const Rgb color = crown ? Rgb{0.19F, 0.23F, 0.26F} : Rgb{0.14F, 0.17F, 0.20F};
                const Clip center =
                    project(camera.view({0, 0}, crown ? pose.half_height : -pose.half_height));
                for (std::size_t i = 0; i < STOPS; ++i) {
                    mesh.triangle({center, ring[i], ring[(i + 1) % STOPS]}, color);
                }
            }
        }

        constexpr std::array<Point2, 4> ROOM_CORNERS{{{-1, -1}, {1, -1}, {1, 1}, {-1, 1}}};
        constexpr double ROOM_FOCAL = 0.8125;

        void inside_out(Mesh &mesh, const Pose &pose) {
            const double edge = std::min(pose.progress, 1.0 - pose.progress);
            const double turn = edge * edge * edge * (10.0 + (edge * (-15.0 + (6.0 * edge))));
            const Angle yaw = quarter_turn(turn, pose.progress);
            const double arcEnvelope = 4.0 * pose.progress * (1.0 - pose.progress);
            const double reveal = arcEnvelope * arcEnvelope;
            const double squareSine = yaw.sine * yaw.sine;
            const double squareCosine = yaw.cosine * yaw.cosine;
            // The fourth norm bounds each component of the eye displacement. Even
            // at full retreat the eye stays strictly inside all six room planes.
            const double maxRetreat =
                0.90 /
                std::sqrt(std::sqrt((squareSine * squareSine) + (squareCosine * squareCosine)));
            const double rear = std::lerp(0.22, maxRetreat, pose.zoom);
            const double radius = std::lerp(1.0 - ROOM_FOCAL, -rear, reveal);
            const Point2 eye{yaw.sine * radius, -yaw.cosine * radius};
            const Angle pitch = angle(pose.tilt * reveal);
            const Projection project(ROOM_FOCAL, pose.half_height, pose.direction);
            const auto view = [&](const Point2 &position, double height) {
                const double across = position.x - eye.x;
                const double toward = position.z - eye.z;
                const double depth = (yaw.sine * across) - (yaw.cosine * toward);
                return project({(yaw.cosine * across) + (yaw.sine * toward),
                    (pitch.cosine * height) - (pitch.sine * depth),
                    (pitch.cosine * depth) + (pitch.sine * height)});
            };
            Quad lower{};
            Quad upper{};
            for (std::size_t i = 0; i < ROOM_CORNERS.size(); ++i) {
                lower[i] = view(ROOM_CORNERS[i], -pose.half_height);
                upper[i] = view(ROOM_CORNERS[i], pose.half_height);
            }
            const auto wall = [&](std::size_t left, std::size_t right) -> Quad {
                return {upper[left], upper[right], lower[right], lower[left]};
            };
            // Each view ray exits exactly one room face. Signed-w clipping discards
            // the portions behind the eye without a far wall painting over a near one.
            mesh.quad(wall(0, 1), Chart::Source, WHITE);
            mesh.quad(wall(1, 2), Chart::Destination, WHITE);
            mesh.quad(
                wall(2, 3), Chart::Paint, {0.24F, 0.26F, 0.28F}, {0.92F, 0.77F, 0.77F, 0.92F});
            mesh.quad(
                wall(3, 0), Chart::Paint, {0.28F, 0.29F, 0.30F}, {0.77F, 0.92F, 0.92F, 0.77F});
            mesh.quad(lower, Chart::Paint, {0.31F, 0.33F, 0.35F}, {0.92F, 0.65F, 0.82F, 1.09F});
            mesh.quad({upper[3], upper[2], upper[1], upper[0]},
                Chart::Paint,
                {0.16F, 0.18F, 0.20F},
                {0.96F, 0.79F, 0.65F, 0.82F});
        }
    }  // namespace
    void build_mesh(Mesh &mesh, const Pose &pose, Variant variant) {
        switch (variant) {
            case Variant::Solid:
                solid(mesh, pose);
                break;
            case Variant::InsideOut:
                inside_out(mesh, pose);
                break;
        }
    }
}  // namespace hyprimate::workspace::cube::detail
