// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Distance fields made of glyphs and icons (TexturePool::distance_field), so that they stay sharp at
// any size.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "common/parallel.h"
#include "common/stats.h"
#include "polaris/assets/textures/texture_pool.h"
#include "polaris/assets/textures/texture_pool_internal.h"
#include "polaris/core/frame/ui_records.h"

namespace openrac::renderer {

namespace {

// Runs body(begin, end) over [0, n) in bands, on the threads of common/parallel.h.
void in_bands(int n, const std::function<void(int, int)>& body) {
    constexpr int kBands = 16;

    parallel::for_each(kBands, [&](std::size_t band) {
        const int begin =
            static_cast<int>(static_cast<long long>(n) * static_cast<int>(band) / kBands);
        const int end =
            static_cast<int>(static_cast<long long>(n) * (static_cast<int>(band) + 1) / kBands);

        // A band with no rows is not run.
        if (begin < end) {
            body(begin, end);
        }
    });
}

// The index of texel (x, y) of a grid `w` wide.
std::size_t grid_index(int x, int y, int w) {
    return static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x);
}

// A value of 0 to 1 as a byte, 0 to 255, rounded half up.
std::uint8_t unit_byte(float value) {
    return static_cast<std::uint8_t>(std::floor(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f));
}

// The squared distance of every texel to the nearest set texel of its own column, capped at
// `far`, into `column`: down, then up, a band of columns on each thread.
void column_distances(
    const std::vector<std::uint8_t>& inside,
    std::array<int, 2> size,
    int far,
    std::vector<int>& column
) {
    const auto [w, h] = size;

    in_bands(w, [&](int x0, int x1) {
        std::vector<int> run(static_cast<std::size_t>(x1 - x0), far);
        // One row of the band's columns: each run counts the rows since the last set texel, capped
        // at far, and `keep` puts it in the column.
        const auto pass = [&](int y, const auto& keep) {
            // Walk the columns of this band.
            for (int x = x0; x < x1; ++x) {
                const std::size_t i = grid_index(x, y, w);
                int& r = run[static_cast<std::size_t>(x - x0)];
                r = inside[i] ? 0 : std::min(r + 1, far);
                keep(column[i], r);
            }
        };

        // Down each column.
        for (int y = 0; y < h; ++y) {
            pass(y, [](int& c, int r) { c = r; });
        }
        std::fill(run.begin(), run.end(), far);

        // Up each column: the same from below, keeping the nearer, squared.
        for (int y = h - 1; y >= 0; --y) {
            pass(y, [](int& c, int r) {
                const int dy = std::min(c, r);
                c = dy * dy;
            });
        }
    });
}

// The distance along a row of `w` columns to the nearest column with a set texel within reach,
// capped at `far`, into `gap`.
void row_gaps(const int* row, int w, int far, std::vector<int>& gap) {
    int last = far;

    // Left to right: the distance to the nearest column with a set texel within reach.
    for (int x = 0; x < w; ++x) {
        last = row[x] < far * far ? 0 : std::min(last + 1, far);
        gap[static_cast<std::size_t>(x)] = last;
    }

    last = far;

    // Right to left: the same, keeping the nearer.
    for (int x = w - 1; x >= 0; --x) {
        last = row[x] < far * far ? 0 : std::min(last + 1, far);
        gap[static_cast<std::size_t>(x)] = std::min(gap[static_cast<std::size_t>(x)], last);
    }
}

// The least dx^2 + column distance of texel `x` of `row` (`w` wide) within `reach`.
int nearest_in_row(const int* row, int x, int w, int reach) {
    int best = row[x];

    // Try each column offset until dx^2 alone is past the best found.
    for (int dx = 1; dx <= reach && dx * dx < best; ++dx) {
        // The column to the left, when inside the grid.
        if (x >= dx) {
            best = std::min(best, dx * dx + row[x - dx]);
        }

        // The column to the right, when inside the grid.
        if (x + dx < w) {
            best = std::min(best, dx * dx + row[x + dx]);
        }
    }

    return best;
}

// The squared distance of every texel to the nearest texel where `inside` is set, exact up to
// `reach` texels; a farther one is (reach + 1)^2, only known to be farther. The field needs no more
// (its value is clamped there), and bounding it costs a few operations a texel where the full
// transform (Felzenszwalb and Huttenlocher) took about 20 ms for a 1024 x 512 field. A texel's
// distance is the least dx^2 + dy^2 over the set texels, so the columns' nearest dy^2 first, then
// the least dx^2 + column within reach along each row: whole numbers, the same as the full one.
std::vector<float> distance_2d(const std::vector<std::uint8_t>& inside, int w, int h, int reach) {
    const int far = reach + 1;
    std::vector<int> column(cells(w, h));

    column_distances(inside, {w, h}, far, column);
    // Rows, a band of them on each thread.
    std::vector<float> grid(cells(w, h));

    in_bands(h, [&](int y0, int y1) {
        std::vector<int> gap(static_cast<std::size_t>(w));  // to the nearest column within reach

        // Walk the rows of this band.
        for (int y = y0; y < y1; ++y) {
            const int* row = &column[grid_index(0, y, w)];

            row_gaps(row, w, far, gap);

            // For each texel, the least dx^2 + column distance within reach; with no column within
            // reach the texel stays at the far value.
            for (int x = 0; x < w; ++x) {
                const int best = gap[static_cast<std::size_t>(x)] == far
                                     ? row[x]
                                     : nearest_in_row(row, x, w, reach);

                grid[grid_index(x, y, w)] = static_cast<float>(best);
            }
        }
    });

    return grid;
}

// A source picture's alpha, read clamped to its edges.
struct AlphaSource {
    const Rgba8Image& src;

    [[nodiscard]] float alpha(int x, int y) const {
        x = std::clamp(x, 0, src.width - 1);
        y = std::clamp(y, 0, src.height - 1);
        return static_cast<float>(src.pixels[grid_index(x, y, src.width) * 4 + 3]);
    }
};

// The highest alpha in the 5 x 5 neighbourhood of source texel (x, y).
float neighbourhood_alpha(const AlphaSource& source, int x, int y) {
    float m = 0.0f;

    // Walk the neighbourhood's rows.
    for (int dy = -2; dy <= 2; ++dy) {
        // Walk the neighbourhood's texels in this row.
        for (int dx = -2; dx <= 2; ++dx) {
            m = std::max(m, source.alpha(x + dx, y + dy));
        }
    }

    return m;
}

// For each source texel, the highest alpha in its 5 x 5 neighbourhood.
std::vector<float> local_alpha(const AlphaSource& source) {
    const Rgba8Image& src = source.src;
    std::vector<float> local(cells(src.width, src.height));

    // Walk the rows of the source.
    for (int y = 0; y < src.height; ++y) {
        // Walk the texels of this row.
        for (int x = 0; x < src.width; ++x) {
            local[grid_index(x, y, src.width)] = neighbourhood_alpha(source, x, y);
        }
    }

    return local;
}

// The Catmull-Rom cubic's four weights at `t`.
std::array<float, 4> cubic_weights(float t) {
    const float t2 = t * t;
    const float t3 = t2 * t;

    return {
        (-t3 + 2.0f * t2 - t) * 0.5f,
        (3.0f * t3 - 5.0f * t2 + 2.0f) * 0.5f,
        (-3.0f * t3 + 4.0f * t2 + t) * 0.5f,
        (t3 - t2) * 0.5f
    };
}

// The alpha read through a Catmull-Rom cubic, not the bilinear filter: a bilinear edge bends at
// every source texel, so a 16-pixel glyph drawn large gets lumpy curves (the save list's planet
// names). The cubic's curves are smooth across texels, and it passes through every texel, so thin
// strokes, accents and the TM sign keep their weight.
float smooth_alpha(const AlphaSource& source, int x0, int y0, float fx, float fy) {
    const std::array<float, 4> wx = cubic_weights(fx);
    const std::array<float, 4> wy = cubic_weights(fy);
    float sum = 0.0f;

    // Mix four rows of four texels with the cubic's weights.
    for (int j = 0; j < 4; ++j) {
        float row = 0.0f;

        // One row of four texels.
        for (int i = 0; i < 4; ++i) {
            row += wx[static_cast<std::size_t>(i)] * source.alpha(x0 - 1 + i, y0 - 1 + j);
        }

        sum += wy[static_cast<std::size_t>(j)] * row;
    }

    return sum;
}

// A field's shape at its scale: R (the glyph's own opacity), and which texels are inside.
struct FieldShape {
    Rgba8Image out;
    std::vector<std::uint8_t> inside;
    std::vector<std::uint8_t> outside;
};

// A field texel's position in the source: its top-left source texel and its weights.
struct SourcePoint {
    int x0;
    int y0;
    float fx;
    float fy;
};

// What a field texel's shape is made from: the source, its texels' neighbourhood alpha and the
// alpha of opaque.
struct ShapeSource {
    AlphaSource source;
    const std::vector<float>& local;
    float opaque;
};

// The glyph's own opacity at `p` (R), and whether the texel is inside the shape.
std::pair<float, bool> shape_at(const ShapeSource& s, const SourcePoint& p) {
    const Rgba8Image& src = s.source.src;

    const auto local_at = [&](int x, int y) {
        x = std::clamp(x, 0, src.width - 1);
        y = std::clamp(y, 0, src.height - 1);
        return s.local[grid_index(x, y, src.width)];
    };
    const auto [x0, y0, fx, fy] = p;
    // Only the alpha is filtered: the field is made from it alone.
    const float a00 = s.source.alpha(x0, y0);
    const float a10 = s.source.alpha(x0 + 1, y0);
    const float a01 = s.source.alpha(x0, y0 + 1);
    const float a11 = s.source.alpha(x0 + 1, y0 + 1);
    const float alpha = smooth_alpha(s.source, x0, y0, fx, fy);
    // R: the glyph's own opacity here, from the nearest opaque-enough texel of the four (so it
    // holds up to the edge instead of fading with the filter), 0..1 as 0..255.
    const float near_alpha = std::max(std::max(a00, a10), std::max(a01, a11));

    const float near_local =
        (local_at(x0, y0) * (1.0f - fx) + local_at(x0 + 1, y0) * fx) * (1.0f - fy)
        + (local_at(x0, y0 + 1) * (1.0f - fx) + local_at(x0 + 1, y0 + 1) * fx) * fy;
    const float edge = std::max(near_local * 0.5f, s.opaque / 32.0f);

    const float own =
        alpha >= edge ? std::max(alpha, std::min(near_alpha, alpha * 2.0f)) : near_alpha;

    return {own, alpha >= edge};
}

// The field's shape at `scale` times the source: the glyphs' shape is at least half as opaque as
// the glyph is nearby (a source texel's 5 x 5 neighbourhood), so a font that fades its glyphs
// downwards in their alpha keeps its lower part and one that does not keeps its weight; below a
// 32nd of opaque is always outside.
FieldShape field_shape(const Rgba8Image& src, int scale, float opaque) {
    const int w = src.width * scale;
    const int h = src.height * scale;
    const AlphaSource source{src};
    const std::vector<float> local = local_alpha(source);
    const ShapeSource shape_source{source, local, opaque};

    FieldShape shape{
        Rgba8Image(w, h),
        std::vector<std::uint8_t>(cells(w, h)),
        std::vector<std::uint8_t>(cells(w, h))
    };
    // Each field column's left source column and weight, the same in every row.
    std::vector<int> column0(static_cast<std::size_t>(w));
    std::vector<float> column_weight(static_cast<std::size_t>(w));

    // Each output column's left source column and weight, the same in every row.
    for (int x = 0; x < w; ++x) {
        const float sx = (static_cast<float>(x) + 0.5f) / static_cast<float>(scale) - 0.5f;

        column0[static_cast<std::size_t>(x)] = static_cast<int>(std::floor(sx));
        column_weight[static_cast<std::size_t>(x)] = sx - std::floor(sx);
    }

    in_bands(h, [&](int band_begin, int band_end) {
        // Make each output row of the band from the cubic filter of the alpha.
        for (int y = band_begin; y < band_end; ++y) {
            const float sy = (static_cast<float>(y) + 0.5f) / static_cast<float>(scale) - 0.5f;
            const int y0 = static_cast<int>(std::floor(sy));
            const float fy = sy - static_cast<float>(y0);

            // Walk the texels of this output row.
            for (int x = 0; x < w; ++x) {
                const std::size_t i = grid_index(x, y, w);
                const auto [own, in] = shape_at(
                    shape_source,
                    {column0[static_cast<std::size_t>(x)],
                     y0,
                     column_weight[static_cast<std::size_t>(x)],
                     fy}
                );

                shape.out.pixels[i * 4 + 0] = unit_byte(own / opaque);
                shape.out.pixels[i * 4 + 1] = 0;
                shape.out.pixels[i * 4 + 2] = 0;
                shape.inside[i] = in;
                shape.outside[i] = !in;
            }
        }
    });

    return shape;
}

// The field's alpha (A) from the shape's two distances: 0.5 at the edge, `scale` field texels a
// source texel.
void field_alpha(FieldShape& field, int scale) {
    const int w = field.out.width;
    const int h = field.out.height;
    const float spread = 2.0f * static_cast<float>(scale);  // two source texels either side
    const std::vector<float> to_inside = distance_2d(field.inside, w, h, 2 * scale);
    const std::vector<float> to_outside = distance_2d(field.outside, w, h, 2 * scale);

    in_bands(h, [&](int band_begin, int band_end) {
        // Turn the two distances into the field's alpha, 0.5 at the edge.
        for (std::size_t i = grid_index(0, band_begin, w); i < grid_index(0, band_end, w); ++i) {
            const float signed_distance =
                field.inside[i] ? std::sqrt(to_outside[i]) : -std::sqrt(to_inside[i]);
            const float value = 0.5f + signed_distance / (2.0f * spread);
            field.out.pixels[i * 4 + 3] = unit_byte(value);
        }
    });
}

// The hash of `src`'s whole contents: its size, its alpha scale (`full`) and its texels.
std::uint64_t content_hash(const Rgba8Image& src, bool full) {
    const std::uint64_t shape = static_cast<std::uint64_t>(src.width) << 32
                                | static_cast<std::uint64_t>(src.height) << 1 | (full ? 1u : 0u);

    return hash_bytes(src.pixels.data(), src.pixels.size()) ^ (shape * 0x9E3779B97F4A7C15ull);
}

// A sample of about 256 texels spread over `src`, hashed FNV-1a style with its size.
std::uint64_t texel_sample(const Rgba8Image& src) {
    std::uint64_t sample =
        static_cast<std::uint64_t>(src.width) * 65'536 + static_cast<std::uint64_t>(src.height);
    const std::size_t step = std::max<std::size_t>(4, src.pixels.size() / 256 / 4 * 4);

    // Sample about 256 texels spread over the source, hashed FNV-1a style.
    for (std::size_t i = 0; i < src.pixels.size(); i += step) {
        std::uint32_t texel_word = 0;

        std::memcpy(&texel_word, &src.pixels[i], 4);
        sample = (sample ^ texel_word) * 1099511628211ull;
    }

    return sample;
}

}  // namespace

TextureHandle TexturePool::distance_field(TextureHandle source) {
    const Rgba8Image& src = image(source);

    // A source of no size has no field; it is drawn as it is.
    if (src.width <= 0 || src.height <= 0) {
        return source;
    }

    // Looked up first by the handle and a sample of its texels (cheap: this runs for every text
    // draw), then by the source's whole contents: the pool gives the same glyph page a new handle
    // whenever it converts the page again, and a field keyed by handle alone would be made again
    // each time, about 15 ms of CPU for a 256 x 128 page (measured). The full field is made only
    // for new contents.
    const std::uint64_t sample = texel_sample(src);

    // The same handle with the same sample reuses its field.
    if (auto seen = m_field_of_handle.find(source);
        seen != m_field_of_handle.end() && seen->second.first == sample) {
        m_entries[seen->second.second - 1].last_used = m_frame;
        return seen->second.second;
    }

    const std::uint64_t hash = content_hash(src, alpha_scale(source) == AlphaScale::Full);

    // A field already made for the same contents is used again.
    if (auto it = m_distance_fields.find(hash); it != m_distance_fields.end()) {
        m_field_of_handle[source] = {sample, it->second};
        m_entries[it->second - 1].last_used = m_frame;
        return it->second;
    }

    // Dropped a little while ago: its texels are kept.
    const auto resting = std::find_if(
        m_resting_fields.begin(), m_resting_fields.end(), [hash](const RestingField& field) {
            return field.hash == hash;
        }
    );

    // A field dropped a little while ago comes back without being made again.
    if (resting != m_resting_fields.end()) {
        RestingField field = std::move(*resting);

        m_resting_fields.erase(resting);
        return add_field(std::move(field.image), std::move(field.name), hash, sample, source);
    }

    // Timed apart in a capture: the HUD's frame that makes one is a hitch.
    const stats::Scope timing("distance field");
    constexpr int kScale = 4;
    const float opaque = alpha_scale(source) == AlphaScale::Full ? 255.0f : 128.0f;
    FieldShape field = field_shape(src, kScale, opaque);

    field_alpha(field, kScale);
    ++m_fields_made;

    return add_field(
        std::move(field.out), name(source) + " (distance field)", hash, sample, source
    );
}

TextureHandle TexturePool::add_field(
    Rgba8Image image,
    std::string name,
    std::uint64_t hash,
    std::uint64_t sample,
    TextureHandle source
) {
    const TextureHandle handle = add(std::move(image), AlphaScale::Full, std::move(name));

    m_entries[handle - 1].field = true;
    m_entries[handle - 1].field_hash = hash;
    m_distance_fields.emplace(hash, handle);
    m_field_of_handle[source] = {sample, handle};

    return handle;
}

}  // namespace openrac::renderer
