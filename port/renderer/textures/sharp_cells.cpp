// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Sharper pictures of parts of the 2D layer's textures (sharp_cells.h).

#include "sharp_cells.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>

namespace openrac::renderer::sharp_cells {
namespace {

// One owner's pages, never empty, shared with a picture() that reads them.
struct Owned {
    Owner owner = kBuiltIn;
    std::shared_ptr<const std::vector<Page>> pages;
};

std::mutex g_lock;
// The built-ins' first, then the mods' in the order they first set pages.
std::vector<Owned> g_owners;

bool matches(const Page& page, int width, int height, const std::uint8_t* rgba) {
    // A page made for another size, or with no cells, cannot match.
    if (page.width != width || page.height != height || page.cells.empty()) {
        return false;
    }

    // Every cell must lie inside the texture and hold its whole RGB picture.
    for (const Cell& c : page.cells) {
        // A cell out of the texture or with the wrong number of bytes never matches.
        if (c.x < 0 || c.y < 0 || c.x + c.w > width || c.y + c.h > height
            || c.rgb.size() != static_cast<std::size_t>(c.w * c.h * 3)) {
            return false;
        }

        // Compare the cell's colours with the texture's, texel by texel.
        for (int y = 0; y < c.h; ++y) {
            // Walk the texels of this row of the cell.
            for (int x = 0; x < c.w; ++x) {
                const std::uint8_t* t =
                    rgba
                    + (static_cast<std::size_t>(c.y + y) * static_cast<std::size_t>(width)
                       + static_cast<std::size_t>(c.x + x))
                          * 4;
                const std::uint8_t* want = c.rgb.data() + static_cast<std::size_t>(y * c.w + x) * 3;

                // One colour that differs means this is another texture; alpha is not compared.
                if (t[0] != want[0] || t[1] != want[1] || t[2] != want[2]) {
                    return false;
                }
            }
        }
    }

    return true;
}

// The page's cells' own pictures put in `out`, the texture `s` times as big.
void draw_cells(const Page& page, int s, Picture& out) {
    // Draw each cell that has its sharp picture.
    for (const Cell& c : page.cells) {
        // A cell whose sharp picture is the wrong size is left as the scaled texture shows it.
        if (c.sharp.size() != static_cast<std::size_t>(c.w * s * c.h * s * 3)) {
            continue;
        }

        // Copy the cell's sharp picture over its place, `s` times as big.
        for (int y = 0; y < c.h * s; ++y) {
            // Walk the texels of this row.
            for (int x = 0; x < c.w * s; ++x) {
                const std::uint8_t* from =
                    c.sharp.data() + static_cast<std::size_t>(y * c.w * s + x) * 3;
                std::uint8_t* o =
                    out.pixels.data()
                    + (static_cast<std::size_t>(c.y * s + y) * static_cast<std::size_t>(out.width)
                       + static_cast<std::size_t>(c.x * s + x))
                          * 4;
                o[0] = from[0];
                o[1] = from[1];
                o[2] = from[2];
            }
        }
    }
}

// Whether the atlas part from `left`, `top` to `right`, `bottom` (inclusive) has a texel with any
// opacity.
bool any_texel(
    const std::uint8_t* atlas, int atlas_width, int left, int top, int right, int bottom
) {
    // Walk the part's rows, stopping at the first texel with any alpha.
    for (int y = top; y <= bottom; ++y) {
        // Walk the texels of this row.
        for (int x = left; x <= right; ++x) {
            const std::size_t at =
                (static_cast<std::size_t>(y) * static_cast<std::size_t>(atlas_width)
                 + static_cast<std::size_t>(x))
                * 4;

            // Any opacity at all counts: a faint pixel is still the pack's.
            if (atlas[at + 3] != 0) {
                return true;
            }
        }
    }

    return false;
}

// Makes the texels from `x0`, `y0` to before `x1`, `y1` of `rgba` (`width` wide) clear and black.
void clear(std::uint8_t* rgba, int width, int x0, int y0, int x1, int y1) {
    // Clear the rectangle one row at a time.
    for (int y = y0; y < y1; ++y) {
        std::fill_n(
            rgba
                + (static_cast<std::size_t>(y) * static_cast<std::size_t>(width)
                   + static_cast<std::size_t>(x0))
                      * 4,
            static_cast<std::size_t>(std::max(x1 - x0, 0)) * 4,
            std::uint8_t{0}
        );
    }
}

}  // namespace

void set(Owner owner, std::vector<Page> pages) {
    std::shared_ptr<const std::vector<Page>> kept;

    // No pages means the owner's entry is removed below.
    if (!pages.empty()) {
        kept = std::make_shared<const std::vector<Page>>(std::move(pages));
    }

    // The pages replaced, freed after the lock.
    std::shared_ptr<const std::vector<Page>> old;
    const std::lock_guard guard(g_lock);

    const auto found = std::find_if(g_owners.begin(), g_owners.end(), [&](const Owned& o) {
        return o.owner == owner;
    });

    // An owner already known has its pages replaced, or is removed when it sets none.
    if (found != g_owners.end()) {
        old = std::move(found->pages);

        // New pages take the old ones' place; none removes the owner.
        if (kept) {
            found->pages = std::move(kept);
        } else {
            g_owners.erase(found);
        }
    } else if (kept) {
        g_owners.insert(owner == kBuiltIn ? g_owners.begin() : g_owners.end(), {owner, kept});
    }
}

void set(std::vector<Page> pages) {
    set(kBuiltIn, std::move(pages));
}

bool picture(int width, int height, const std::uint8_t* rgba, Picture& out) {
    std::vector<std::shared_ptr<const std::vector<Page>>> owned;

    {
        const std::lock_guard guard(g_lock);
        owned.reserve(g_owners.size());

        // Copy the page lists under the lock and match without it.
        for (const Owned& o : g_owners) {
            owned.push_back(o.pages);
        }
    }
    // The matching pages, first first: the first sets the scale, the others of that scale join.
    std::vector<const Page*> found;
    int s = 0;

    // Find every page that matches, all at the first match's scale.
    for (const auto& pages : owned) {
        // Walk this owner's pages in order.
        for (const Page& page : *pages) {
            const int scale = std::clamp(page.scale, 1, 16);

            // A page of another scale than the first match's is skipped.
            if ((s == 0 || scale == s) && matches(page, width, height, rgba)) {
                s = scale;
                found.push_back(&page);
            }
        }
    }

    // No page matches, so the caller keeps the game's texture.
    if (found.empty()) {
        return false;
    }

    out.width = width * s;
    out.height = height * s;
    out.pixels.resize(
        static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height) * 4
    );
    // Each column's two source columns and its weight, the same in every row (in 1/256ths).
    const auto taps = [s](int size,
                          int out,
                          std::vector<int>& first,
                          std::vector<int>& second,
                          std::vector<int>& weight) {
        first.resize(static_cast<std::size_t>(out));
        second.resize(static_cast<std::size_t>(out));
        weight.resize(static_cast<std::size_t>(out));

        // Each output texel's two source texels and the weight of the second, in 1/256ths.
        for (int i = 0; i < out; ++i) {
            const float at = (static_cast<float>(i) + 0.5f) / static_cast<float>(s) - 0.5f;
            const int lo = static_cast<int>(std::floor(at));

            first[static_cast<std::size_t>(i)] = std::clamp(lo, 0, size - 1);
            second[static_cast<std::size_t>(i)] = std::clamp(lo + 1, 0, size - 1);
            weight[static_cast<std::size_t>(i)] =
                static_cast<int>(std::lround((at - static_cast<float>(lo)) * 256.0f));
        }
    };
    std::vector<int> x0, x1, wx, y0, y1, wy;
    taps(width, out.width, x0, x1, wx);
    taps(height, out.height, y0, y1, wy);
    // Every texel scaled up as the GPU's linear filter reads it, so the rest of the texture looks
    // as it did.
    const auto at = [&](int x, int y) {
        return rgba
               + (static_cast<std::size_t>(y) * static_cast<std::size_t>(width)
                  + static_cast<std::size_t>(x))
                     * 4;
    };
    std::uint8_t* o = out.pixels.data();

    // Scale the whole texture with the bilinear taps worked out above.
    for (int y = 0; y < out.height; ++y) {
        const int ty = wy[static_cast<std::size_t>(y)];

        // Walk the texels of this output row.
        for (int x = 0; x < out.width; ++x, o += 4) {
            const int tx = wx[static_cast<std::size_t>(x)];

            const std::uint8_t* a =
                at(x0[static_cast<std::size_t>(x)], y0[static_cast<std::size_t>(y)]);
            const std::uint8_t* b =
                at(x1[static_cast<std::size_t>(x)], y0[static_cast<std::size_t>(y)]);
            const std::uint8_t* c =
                at(x0[static_cast<std::size_t>(x)], y1[static_cast<std::size_t>(y)]);
            const std::uint8_t* d =
                at(x1[static_cast<std::size_t>(x)], y1[static_cast<std::size_t>(y)]);

            // Mix the four source texels for each channel, then round the 16.16 result.
            for (int k = 0; k < 4; ++k) {
                const int top = a[k] * (256 - tx) + b[k] * tx;
                const int bottom = c[k] * (256 - tx) + d[k] * tx;

                o[k] = static_cast<std::uint8_t>((top * (256 - ty) + bottom * ty + 32768) >> 16);
            }
        }
    }

    // The cells' own pictures, over their colours; their opacity stays the texture's. The last
    // page's first, so an earlier page's are drawn over them.
    for (auto page = found.rbegin(); page != found.rend(); ++page) {
        draw_cells(**page, s, out);
    }

    return true;
}

bool unpainted(
    int width,
    int height,
    const std::uint8_t* rgba,
    std::vector<std::uint8_t>& game,
    std::vector<Found>& cells
) {
    std::vector<std::shared_ptr<const std::vector<Page>>> owned;

    {
        const std::lock_guard guard(g_lock);
        owned.reserve(g_owners.size());

        // Copy the page lists under the lock and match without it.
        for (const Owned& o : g_owners) {
            owned.push_back(o.pages);
        }
    }
    cells.clear();

    // Put back the game's own texels under every matching page's cells.
    for (const auto& pages : owned) {
        // Walk this owner's pages in order.
        for (const Page& page : *pages) {
            const bool known = std::all_of(page.cells.begin(), page.cells.end(), [](const Cell& c) {
                return c.game.size() == static_cast<std::size_t>(c.w * c.h * 4);
            });

            // A page missing any cell's game texels, or that does not match, is skipped.
            if (!known || !matches(page, width, height, rgba)) {
                continue;
            }

            // The first match starts from a copy of the texture.
            if (cells.empty()) {
                game.assign(
                    rgba,
                    rgba + static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4
                );
            }

            // Put each cell's game texels back and note the cell.
            for (const Cell& c : page.cells) {
                // Copy the cell's game texels row by row.
                for (int y = 0; y < c.h; ++y) {
                    std::copy_n(
                        c.game.data() + static_cast<std::size_t>(y * c.w) * 4,
                        static_cast<std::size_t>(c.w) * 4,
                        game.data()
                            + (static_cast<std::size_t>(c.y + y) * static_cast<std::size_t>(width)
                               + static_cast<std::size_t>(c.x))
                                  * 4
                    );
                }

                cells.push_back(
                    {c.x,
                     c.y,
                     c.w,
                     c.h,
                     std::clamp(page.scale, 1, 16),
                     c.sharp,
                     c.blank,
                     c.glyphs,
                     page.atlas,
                     page.shown,
                     page.font}
                );
            }
        }
    }

    return !cells.empty();
}

void draw_glyphs(
    const Found& c,
    int atlas_width,
    int atlas_height,
    const std::uint8_t* atlas,
    int width,
    int height,
    std::uint8_t* rgba
) {
    // Nothing is drawn without an atlas to read from, or with one of no size.
    if (c.atlas == nullptr || c.atlas->width <= 0 || atlas_width <= 0 || atlas_height <= 0) {
        return;
    }

    const double k = static_cast<double>(atlas_width) / c.atlas->width;
    const double scale = c.scale;

    // Draw each glyph from its part of the atlas, scaled to its place in the picture.
    for (const Glyph& g : c.glyphs) {
        const double sx = g.ax * k, sy = g.ay * k, sw = g.aw * k, sh = g.ah * k;
        const double dx = g.x * scale, dy = g.y * scale, dw = g.w * scale, dh = g.h * scale;

        // A glyph or atlas part of no size has nothing to draw.
        if (dw <= 0.0 || dh <= 0.0 || sw <= 0.0 || sh <= 0.0) {
            continue;
        }

        // The part's own texels only, so a neighbour in the atlas never shows at its edge.
        const int left = std::clamp(static_cast<int>(sx), 0, atlas_width - 1);
        const int top = std::clamp(static_cast<int>(sy), 0, atlas_height - 1);

        const int right =
            std::clamp(static_cast<int>(std::ceil(sx + sw)) - 1, left, atlas_width - 1);
        const int bottom =
            std::clamp(static_cast<int>(std::ceil(sy + sh)) - 1, top, atlas_height - 1);
        const auto texel = [&](int x, int y, int ch) {
            x = std::clamp(x, left, right);
            y = std::clamp(y, top, bottom);
            return static_cast<double>(
                atlas
                    [(static_cast<std::size_t>(y) * static_cast<std::size_t>(atlas_width)
                      + static_cast<std::size_t>(x))
                         * 4
                     + static_cast<std::size_t>(ch)]
            );
        };
        const int x0 = std::max(static_cast<int>(std::floor(dx)), 0);
        const int y0 = std::max(static_cast<int>(std::floor(dy)), 0);
        const int x1 = std::min(static_cast<int>(std::ceil(dx + dw)), width);
        const int y1 = std::min(static_cast<int>(std::ceil(dy + dh)), height);

        // A pack's own key takes the place whole, so its shape can be smaller than the game's.
        if (g.replaces && any_texel(atlas, atlas_width, left, top, right, bottom)) {
            clear(rgba, width, x0, y0, x1, y1);
        }

        // Walk the output rows the glyph covers.
        for (int y = y0; y < y1; ++y) {
            const double fy = sy + (y + 0.5 - dy) * sh / dh - 0.5;
            const int ty = static_cast<int>(std::floor(fy));
            const double wy = fy - ty;

            // Walk the texels of this output row.
            for (int x = x0; x < x1; ++x) {
                const double fx = sx + (x + 0.5 - dx) * sw / dw - 0.5;
                const int tx = static_cast<int>(std::floor(fx));
                const double wx = fx - tx;
                double src[4];

                // Read the atlas bilinearly, per channel.
                for (int ch = 0; ch < 4; ++ch) {
                    const double upper = texel(tx, ty, ch) * (1 - wx) + texel(tx + 1, ty, ch) * wx;

                    const double lower =
                        texel(tx, ty + 1, ch) * (1 - wx) + texel(tx + 1, ty + 1, ch) * wx;
                    src[ch] = upper * (1 - wy) + lower * wy;
                }

                // Alpha as the GS reads it, as in every texture here: 0x80 is opaque.
                const double alpha = std::min(src[3], 128.0);
                const double a = alpha / 128.0;

                std::uint8_t* o = rgba
                                  + (static_cast<std::size_t>(y) * static_cast<std::size_t>(width)
                                     + static_cast<std::size_t>(x))
                                        * 4;

                // Lay the colour over the texel by the glyph's alpha.
                for (int ch = 0; ch < 3; ++ch) {
                    o[ch] = static_cast<std::uint8_t>(std::lround(src[ch] * a + o[ch] * (1 - a)));
                }

                o[3] = static_cast<std::uint8_t>(std::lround(alpha + o[3] * (1 - a)));
            }
        }
    }
}

namespace {

// A picture's texel (x, y) clamped into the box left..right, top..bottom, channel `ch`.
double box_texel(const Picture& p, int x, int y, int ch, int left, int top, int right, int bottom) {
    x = std::clamp(x, left, right);
    y = std::clamp(y, top, bottom);
    return p.pixels
        [(static_cast<std::size_t>(y) * static_cast<std::size_t>(p.width)
          + static_cast<std::size_t>(x))
             * 4
         + static_cast<std::size_t>(ch)];
}

// Picture `p` read smoothly at (fx, fy) (texel centres at whole numbers) within the box.
double box_read(
    const Picture& p, double fx, double fy, int ch, int left, int top, int right, int bottom
) {
    const int x = static_cast<int>(std::floor(fx)), y = static_cast<int>(std::floor(fy));
    const double wx = fx - x, wy = fy - y;

    const double upper = box_texel(p, x, y, ch, left, top, right, bottom) * (1 - wx)
                         + box_texel(p, x + 1, y, ch, left, top, right, bottom) * wx;
    const double lower = box_texel(p, x, y + 1, ch, left, top, right, bottom) * (1 - wx)
                         + box_texel(p, x + 1, y + 1, ch, left, top, right, bottom) * wx;

    return upper * (1 - wy) + lower * wy;
}

// A box of `out` (out texels, k of them an atlas pixel): its pixel range.
struct Box {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};

Box out_box(const Picture& out, double k, int ax, int ay, int aw, int ah) {
    return {
        std::clamp(static_cast<int>(std::lround(ax * k)), 0, out.width),
        std::clamp(static_cast<int>(std::lround(ay * k)), 0, out.height),
        std::clamp(static_cast<int>(std::lround((ax + aw) * k)), 0, out.width),
        std::clamp(static_cast<int>(std::lround((ay + ah) * k)), 0, out.height)
    };
}

// Whether a box of `out` is fully clear.
bool box_clear(const Picture& out, Box b) {
    return b.x1 <= b.x0 || b.y1 <= b.y0
           || !any_texel(out.pixels.data(), out.width, b.x0, b.y0, b.x1 - 1, b.y1 - 1);
}

// The square `g` of the atlas drawn from the font picture `font`: white where the glyph is, with
// a grey edge one font texel to the right, as the keys' glyphs look (alpha 0x80 opaque).
void draw_font_glyph(const FontGlyph& g, int font_width, const Picture& font, Picture& out, Box b) {
    const double kf = static_cast<double>(font.width) / font_width;
    const int left = static_cast<int>(g.fx * kf), top = static_cast<int>(g.fy * kf);
    const int right = std::min(static_cast<int>((g.fx + g.fw) * kf), font.width) - 1;
    const int bottom = std::min(static_cast<int>((g.fy + g.fh) * kf), font.height) - 1;

    // Walk the output rows of the glyph's square.
    for (int y = b.y0; y < b.y1; ++y) {
        // The point in the font's texels.
        const double v = g.fy + (y + 0.5 - b.y0) * g.fh / (b.y1 - b.y0);

        // Walk the texels of this output row.
        for (int x = b.x0; x < b.x1; ++x) {
            const double u = g.fx + (x + 0.5 - b.x0) * g.fw / (b.x1 - b.x0);

            // The cell's point under (at, v): mirrored, and each copy moved down.
            const auto cover = [&](double at) {
                const double from = g.mirror ? 2.0 * g.fx + g.fw - at : at;
                double a = 0.0;

                // Take the strongest of the two copies of the glyph, each moved down by its own
                // amount.
                for (const int down : {g.first, g.second}) {
                    a = std::max(
                        a,
                        box_read(
                            font,
                            from * kf - 0.5,
                            (v - down) * kf - 0.5,
                            3,
                            left,
                            top,
                            right,
                            bottom
                        )
                    );
                }

                return std::min(a, 128.0) / 128.0;
            };
            const double white = cover(u);
            const double edge = cover(u - 1.0) * (1.0 - white);
            const double alpha = white + edge;

            std::uint8_t* o = out.pixels.data()
                              + (static_cast<std::size_t>(y) * static_cast<std::size_t>(out.width)
                                 + static_cast<std::size_t>(x))
                                    * 4;
            const double shade = alpha > 0.0 ? (255.0 * white + 128.0 * edge) / alpha : 0.0;

            o[0] = o[1] = o[2] = static_cast<std::uint8_t>(std::lround(shade));
            o[3] = static_cast<std::uint8_t>(std::lround(alpha * 128.0));
        }
    }
}

// The atlas box `b` of `out` drawn from the same place of `from` (a picture of the atlas at any
// size, `kf` of its pixels an atlas pixel).
void copy_box(const Picture& from, double kf, int ax, int ay, int aw, int ah, Picture& out, Box b) {
    const int left = std::clamp(static_cast<int>(ax * kf), 0, from.width - 1);
    const int top = std::clamp(static_cast<int>(ay * kf), 0, from.height - 1);

    const int right =
        std::clamp(static_cast<int>(std::ceil((ax + aw) * kf)) - 1, left, from.width - 1);
    const int bottom =
        std::clamp(static_cast<int>(std::ceil((ay + ah) * kf)) - 1, top, from.height - 1);

    // Walk the output rows of the box.
    for (int y = b.y0; y < b.y1; ++y) {
        const double fy = (ay + (y + 0.5 - b.y0) * ah / (b.y1 - b.y0)) * kf - 0.5;

        // Walk the texels of this output row.
        for (int x = b.x0; x < b.x1; ++x) {
            const double fx = (ax + (x + 0.5 - b.x0) * aw / (b.x1 - b.x0)) * kf - 0.5;

            std::uint8_t* o = out.pixels.data()
                              + (static_cast<std::size_t>(y) * static_cast<std::size_t>(out.width)
                                 + static_cast<std::size_t>(x))
                                    * 4;

            // Read each channel bilinearly inside the source part.
            for (int ch = 0; ch < 4; ++ch) {
                o[ch] = static_cast<std::uint8_t>(
                    std::lround(box_read(from, fx, fy, ch, left, top, right, bottom))
                );
            }
        }
    }
}

}  // namespace

bool packed_atlas(
    const std::vector<Found>& cells, const Picture* packed, const Picture* font, Picture& out
) {
    const auto with = std::find_if(cells.begin(), cells.end(), [](const Found& f) {
        return f.atlas != nullptr && !f.glyphs.empty();
    });

    // Only a cell with an atlas and glyphs can be drawn into one.
    if (with == cells.end()) {
        return false;
    }

    const Found& c = *with;

    // An atlas of no size, or neither a pack atlas nor a pack font to draw from, leaves nothing to
    // draw.
    if (c.atlas == nullptr || c.atlas->width <= 0 || c.atlas->height <= 0
        || (packed == nullptr && (font == nullptr || c.font == nullptr))) {
        return false;
    }

    const int base_w = c.atlas->width, base_h = c.atlas->height;
    // As large as the pack's atlas, and enough for the pack's font's glyphs.
    double k = packed != nullptr ? static_cast<double>(packed->width) / base_w : 1.0;

    // With a pack font, the scale also fits its first glyph at the font's own size.
    if (font != nullptr && c.font != nullptr && c.font->width > 0 && !c.font->glyphs.empty()) {
        const FontGlyph& g = c.font->glyphs.front();
        const double font_k = static_cast<double>(font->width) / c.font->width;

        k = std::max(k, font_k * g.fw / std::max(g.aw, 1));
    }

    k = std::clamp(k, 1.0, 16.0);
    out.width = static_cast<int>(std::lround(base_w * k));
    out.height = static_cast<int>(std::lround(base_h * k));
    out.pixels
        .assign(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height) * 4, 0);

    // The pack's own atlas first.
    if (packed != nullptr && packed->width > 0 && packed->height > 0) {
        copy_box(
            *packed,
            static_cast<double>(packed->width) / base_w,
            0,
            0,
            base_w,
            base_h,
            out,
            {0, 0, out.width, out.height}
        );
    }

    // The font's glyphs the pack's atlas leaves out, from the pack's font.
    if (font != nullptr && c.font != nullptr && font->width > 0 && font->height > 0) {
        // Draw from the font each glyph the pack's atlas left empty.
        for (const FontGlyph& g : c.font->glyphs) {
            const Box b = out_box(out, k, g.ax, g.ay, g.aw, g.ah);

            // A glyph the pack's atlas already draws is left as it is.
            if (box_clear(out, b)) {
                draw_font_glyph(g, c.font->width, *font, out, b);
            }
        }
    }

    // The rest it leaves out as the dump shows them; a plate stays clear, so the game's shows.
    if (c.shown != nullptr && c.shown->width > 0) {
        const double ks = static_cast<double>(c.shown->width) / base_w;

        // Walk every cell's glyphs.
        for (const Found& cell : cells) {
            // Walk this cell's glyphs.
            for (const Glyph& g : cell.glyphs) {
                const Box b = out_box(out, k, g.ax, g.ay, g.aw, g.ah);

                // A part that replaces its place, or one already drawn, is left as it is.
                if (!g.replaces && box_clear(out, b)) {
                    copy_box(*c.shown, ks, g.ax, g.ay, g.aw, g.ah, out, b);
                }
            }
        }
    }

    return true;
}

}  // namespace openrac::renderer::sharp_cells
