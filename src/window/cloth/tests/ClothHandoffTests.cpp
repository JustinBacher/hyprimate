#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

#include "Check.hpp"
#include "shared/CheckpointRing.hpp"
#include "window/cloth/ClothHandoff.hpp"

void checkpoint_ring_retention() {
    using namespace hyprimate;
    namespace handoff = hyprimate::cloth_detail::handoff;
    CheckpointRing<handoff::Buffer, 8> drawn;
    const auto tagged = [](std::byte tag) {
        handoff::Buffer buffer{};
        buffer[0] = tag;
        return buffer;
    };
    const auto publish =
        [&](handoff::Buffer &candidate, std::uint64_t serial, std::uint64_t retain_from) {
            return drawn.record(
                serial, retain_from, [&](handoff::Buffer &entry) { entry.swap(candidate); });
        };
    const auto has = [&](std::uint64_t serial, std::byte tag) {
        const auto *entry = drawn.find(serial);
        return entry && (*entry)[0] == tag;
    };
    for (std::uint64_t serial = 10; serial <= 17; ++serial) {
        auto candidate = tagged(std::byte{static_cast<unsigned char>(serial)});
        CHECK(publish(candidate, serial, 0));
    }
    // A fence protecting every slot refuses the new record (store not invoked,
    // candidate untouched) instead of evicting the oldest protected checkpoint.
    auto candidate = tagged(std::byte{18});
    CHECK(!publish(candidate, 18, 10));
    CHECK(candidate[0] == std::byte{18});
    CHECK(!drawn.find(18));
    for (std::uint64_t serial = 10; serial <= 17; ++serial)
        CHECK(has(serial, std::byte{static_cast<unsigned char>(serial)}));
    // With part of the history below the fence, only the oldest released slot goes.
    candidate = tagged(std::byte{18});
    CHECK(publish(candidate, 18, 14));
    CHECK(!drawn.find(10));
    CHECK(has(18, std::byte{18}));
    for (std::uint64_t serial = 14; serial <= 17; ++serial)
        CHECK(has(serial, std::byte{static_cast<unsigned char>(serial)}));
    // Without a fence a full ring evicts the oldest entry.
    candidate = tagged(std::byte{19});
    CHECK(publish(candidate, 19, 0));
    CHECK(!drawn.find(11));
    CHECK(has(19, std::byte{19}));
    // Released entries are unfindable and their slots are reused first.
    drawn.discard_before(16);
    CHECK(!drawn.find(14));
    CHECK(!drawn.find(15));
    candidate = tagged(std::byte{20});
    CHECK(publish(candidate, 20, 16));
    CHECK(has(16, std::byte{16}));
    CHECK(has(20, std::byte{20}));
}

int main() {
    using namespace hyprimate;
    using namespace hyprimate::cloth_detail;
    SheetGrid positions = rest_grid(), velocities{};
    for (std::size_t i = 0; i < positions.size(); ++i) {
        positions[i].z = .000031 * static_cast<double>(i);
        velocities[i] = {-.000021 * static_cast<double>(i), .125, -.25};
    }
    handoff::Buffer bytes{};
    CHECK(handoff::encode(positions, velocities, .3F, .75F, 71, bytes));
    SheetGrid decoded{}, decoded_velocities{};
    double opacity = 0, springiness = 0;
    CHECK(handoff::decode(bytes, 71, decoded, decoded_velocities, opacity, springiness));
    CHECK(opacity == static_cast<double>(.3F));
    CHECK(springiness == static_cast<double>(.75F));
    for (std::size_t i = 0; i < positions.size(); ++i) {
        CHECK(decoded[i].x == static_cast<float>(positions[i].x));
        CHECK(decoded[i].y == static_cast<float>(positions[i].y));
        CHECK(decoded[i].z == static_cast<float>(positions[i].z));
        CHECK(decoded_velocities[i].x == static_cast<float>(velocities[i].x));
        CHECK(decoded_velocities[i].y == static_cast<float>(velocities[i].y));
        CHECK(decoded_velocities[i].z == static_cast<float>(velocities[i].z));
    }
    CHECK(!handoff::decode(bytes, 72, decoded, decoded_velocities, opacity, springiness));
    auto corrupt = bytes;
    corrupt[0] ^= std::byte{1};
    CHECK(!handoff::decode(corrupt, 71, decoded, decoded_velocities, opacity, springiness));
    corrupt = bytes;
    handoff::Header header{};
    std::memcpy(&header, corrupt.data(), sizeof(header));
    header.reserved = 1;
    std::memcpy(corrupt.data(), &header, sizeof(header));
    CHECK(!handoff::decode(corrupt, 71, decoded, decoded_velocities, opacity, springiness));
    corrupt = bytes;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    std::memcpy(corrupt.data() + sizeof(handoff::Header), &nan, sizeof(nan));
    CHECK(!handoff::decode(corrupt, 71, decoded, decoded_velocities, opacity, springiness));
    positions[0].x = std::numeric_limits<double>::infinity();
    CHECK(!handoff::encode(positions, velocities, 1, 0, 71, bytes));
    checkpoint_ring_retention();
    return g_failures == 0 ? 0 : 1;
}
