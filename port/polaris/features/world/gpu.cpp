// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The buffers and packed words the level's shaders read (gpu.h).

#include "polaris/features/world/gpu.h"

#include <bit>
#include <cstddef>

namespace openrac::renderer::world {

void upload_records(gpu::TexelBuffer& buffer, std::span<const std::uint32_t> words, bool dynamic) {
    constexpr std::size_t kWordsPerTexel = 4;
    std::vector<std::uint32_t> padded;
    std::span<const std::uint32_t> data = words;

    // Shaders read whole texels: a partial or missing last texel is filled up with zeros.
    if (words.empty() || words.size() % kWordsPerTexel != 0) {
        padded.assign(words.begin(), words.end());
        padded.resize((words.size() / kWordsPerTexel + 1) * kWordsPerTexel, 0);
        data = padded;
    }

    // A dynamic buffer that is still big enough is rewritten in place.
    if (dynamic && data.size_bytes() <= buffer.size()) {
        buffer.update(0, std::as_bytes(data));
        return;
    }

    buffer.write(
        std::as_bytes(data),
        gpu::Format::Rgba32Whole,
        dynamic ? gpu::Usage::Stream : gpu::Usage::Static
    );
}

// ---- Words ----

Words& Words::f(float v) {
    m_words.push_back(std::bit_cast<std::uint32_t>(v));
    return *this;
}

Words& Words::u(std::uint32_t v) {
    m_words.push_back(v);
    return *this;
}

Words& Words::f(std::initializer_list<float> v) {
    // Each float goes in as its bit pattern.
    for (const float x : v) {
        f(x);
    }

    return *this;
}

Words& Words::u(std::initializer_list<std::uint32_t> v) {
    m_words.insert(m_words.end(), v.begin(), v.end());
    return *this;
}

Words& Words::mat(const Mat4& m) {
    // The matrix's 16 floats in order, as bit patterns.
    for (const float x : m) {
        f(x);
    }

    return *this;
}

Words& Words::align4() {
    // Pad with zeros to a whole RGBA texel.
    while (m_words.size() % 4 != 0) {
        m_words.push_back(0);
    }

    return *this;
}

}  // namespace openrac::renderer::world
