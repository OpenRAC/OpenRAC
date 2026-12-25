// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The records the level's shaders read by their number: the words of a record, and their upload.

#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <vector>

#include "polaris/core/math.h"
#include "polaris/gpu/texel_buffer.h"

namespace openrac::renderer::world {

// Replaces the records in `buffer`, which the shaders read as texels of four words, with `words`.
// A part of a texel at the end is filled up with zeros, and it always holds at least one texel. A
// dynamic buffer that is still big enough keeps its place in memory.
void upload_records(gpu::TexelBuffer& buffer, std::span<const std::uint32_t> words, bool dynamic);

// Words of a record: floats by their bits, in order.
class Words {
public:
    // Appends a float by its bits.
    Words& f(float v);
    // Appends a word.
    Words& u(std::uint32_t v);
    // Appends floats by their bits.
    Words& f(std::initializer_list<float> v);
    // Appends words.
    Words& u(std::initializer_list<std::uint32_t> v);
    // Appends a matrix's 16 floats in order.
    Words& mat(const Mat4& m);
    // Pads with zeros to a multiple of four words (a whole texel).
    Words& align4();

    // Returns the words so far.
    std::vector<std::uint32_t>& data() { return m_words; }

    // The read-only form of data().
    [[nodiscard]] const std::vector<std::uint32_t>& data() const { return m_words; }

    // Returns the number of words so far.
    [[nodiscard]] std::size_t size() const { return m_words.size(); }

private:
    // The record's words in order.
    std::vector<std::uint32_t> m_words;
};

}  // namespace openrac::renderer::world
