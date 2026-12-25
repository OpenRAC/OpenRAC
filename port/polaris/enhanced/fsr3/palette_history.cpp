// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The palette history (palette_history.h): the upload of the previous frame's joint matrices.

#include "polaris/enhanced/fsr3/palette_history.h"

#include <algorithm>
#include <cstring>

#include "polaris/core/settings/render_opt.h"
#include "polaris/gpu/buffer.h"
#include "polaris/gpu/rect.h"
#include "polaris/gpu/slots.h"

namespace openrac::enhanced::fsr3_detail {

PaletteHistory::~PaletteHistory() {
    release();
}

void PaletteHistory::release() {
    m_texture.release();
    m_count = m_rows = 0;
    m_data.clear();
}

namespace {
constexpr std::size_t kMatricesPerRow = 256;        // Joint matrices in one texture row.
constexpr int kTexelsPerRow = kMatricesPerRow * 4;  // Its texels, a column of a matrix each.
}  // namespace

void PaletteHistory::upload(std::span<const renderer::Mat4> palette, std::size_t rows, bool reuse) {
    // With reuse, the copy keeps its allocation and pads the last row with zero matrices.
    if (reuse) {
        m_data.resize(rows * kMatricesPerRow);
        std::copy(palette.begin(), palette.end(), m_data.begin());
        std::fill(m_data.begin() + palette.size(), m_data.end(), renderer::Mat4{});
    } else {
        // Keep the original allocation and copy path for byte-for-byte comparisons.
        std::vector<renderer::Mat4> padded(rows * kMatricesPerRow);

        std::copy(palette.begin(), palette.end(), padded.begin());
        m_data.swap(padded);
    }

    // Keep logical height exact on shrink as well: out-of-range sampling must not
    // acquire stale rows, and the final partial row must have the original zero padding.
    if (!reuse || rows != m_rows) {
        m_texture.make(
            {.width = kTexelsPerRow,
             .height = static_cast<int>(rows),
             .format = renderer::gpu::Format::Rgba32Float,
             .sampler = renderer::gpu::kNearest},
            renderer::gpu::bytes_of(m_data)
        );
    } else {
        m_texture.update(
            {.width = kTexelsPerRow, .height = static_cast<int>(rows)},
            renderer::gpu::bytes_of(m_data)
        );
    }

    m_count = palette.size();
    m_rows = rows;
}

void PaletteHistory::update(std::span<const renderer::Mat4> palette) {
    const std::size_t rows =
        std::max(std::size_t{1}, (palette.size() + kMatricesPerRow - 1) / kMatricesPerRow);
    const bool reuse = renderer::render_opt::enabled(renderer::render_opt::Opt::FsrPaletteReuse);

    const bool unchanged =
        reuse && m_texture.id() != 0 && palette.size() == m_count && rows == m_rows
        && (palette.empty()
            || std::memcmp(palette.data(), m_data.data(), palette.size_bytes()) == 0);

    // An unchanged palette keeps the texture as it is.
    if (!unchanged) {
        upload(palette, rows, reuse);
    }

    renderer::gpu::use_texture(2, m_texture.id());
}
}  // namespace openrac::enhanced::fsr3_detail
