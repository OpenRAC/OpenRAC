// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Pictures the game makes of two others and a mask (masked_pictures.h).

#include "masked_pictures.h"

#include <algorithm>
#include <deque>
#include <mutex>

namespace openrac::renderer::masked_pictures {
namespace {

// Bits in a mask byte.
constexpr std::size_t kBitsPerByte = 8;

// The kept layers, set from the game's thread and read by the texture pool's.
struct State {
    std::mutex lock;
    std::deque<std::shared_ptr<const Layers>> kept;  // The newest first.
};

State& state() {
    static State s;

    return s;
}

// The texel of `image` at the place of (`x`, `y`) in a picture of `width` x `height`.
const std::uint8_t* nearest(const Rgba8Image& image, int x, int y, int width, int height) {
    const auto sx = static_cast<std::size_t>(x) * static_cast<std::size_t>(image.width)
                    / static_cast<std::size_t>(width);
    const auto sy = static_cast<std::size_t>(y) * static_cast<std::size_t>(image.height)
                    / static_cast<std::size_t>(height);

    return image.pixels.data() + (sy * static_cast<std::size_t>(image.width) + sx) * 4;
}

}  // namespace

void add(
    std::span<const std::uint8_t> set,
    std::span<const std::uint8_t> clear,
    std::span<const std::uint8_t> mask
) {
    // Two pictures of one size, and one mask bit for each of their bytes, or nothing to keep.
    if (set.size() != clear.size() || set.empty() || mask.size() * kBitsPerByte != set.size()) {
        return;
    }

    auto layers = std::make_shared<Layers>();

    layers->set.assign(set.begin(), set.end());
    layers->clear.assign(clear.begin(), clear.end());
    layers->from_set.resize(set.size());
    layers->made.resize(set.size());

    // Make the picture as the game does: the mask's lowest bit is the first byte.
    for (std::size_t i = 0; i < set.size(); ++i) {
        const bool from_set = ((mask[i / kBitsPerByte] >> (i % kBitsPerByte)) & 1) != 0;

        layers->from_set[i] = from_set ? 1 : 0;
        layers->made[i] = from_set ? set[i] : clear[i];
    }

    State& s = state();
    const std::lock_guard guard(s.lock);

    s.kept.push_front(std::move(layers));

    // The oldest go once there are more than kMaxKept.
    if (s.kept.size() > kMaxKept) {
        s.kept.pop_back();
    }
}

std::shared_ptr<const Layers> find(std::span<const std::uint8_t> bytes) {
    State& s = state();
    const std::lock_guard guard(s.lock);

    // The newest first: the game uploads the map it has just made.
    for (const auto& layers : s.kept) {
        // Only the same bytes are the same picture.
        if (std::ranges::equal(layers->made, bytes)) {
            return layers;
        }
    }

    return nullptr;
}

void forget() {
    State& s = state();
    const std::lock_guard guard(s.lock);

    s.kept.clear();
}

Rgba8Image put_together(
    const Rgba8Image& set,
    const Rgba8Image& clear,
    std::span<const std::uint8_t> from_set,
    int width,
    int height
) {
    // No picture, or a mask that does not cover the game's picture, gives nothing.
    if (set.pixels.empty() || clear.pixels.empty() || width <= 0 || height <= 0
        || from_set.size() != static_cast<std::size_t>(width) * static_cast<std::size_t>(height)) {
        return {};
    }

    Rgba8Image out(std::max(set.width, clear.width), std::max(set.height, clear.height));

    // Each texel from the picture the game's mask names there.
    for (int y = 0; y < out.height; ++y) {
        // Walk the texels of this row.
        for (int x = 0; x < out.width; ++x) {
            const auto mx = static_cast<std::size_t>(x) * static_cast<std::size_t>(width)
                            / static_cast<std::size_t>(out.width);
            const auto my = static_cast<std::size_t>(y) * static_cast<std::size_t>(height)
                            / static_cast<std::size_t>(out.height);
            const bool use_set = from_set[my * static_cast<std::size_t>(width) + mx] != 0;

            const std::uint8_t* texel = use_set ? nearest(set, x, y, out.width, out.height)
                                                : nearest(clear, x, y, out.width, out.height);

            std::copy_n(
                texel, 4, out.pixels.data() + (static_cast<std::size_t>(y) * out.width + x) * 4
            );
        }
    }

    return out;
}

}  // namespace openrac::renderer::masked_pictures
