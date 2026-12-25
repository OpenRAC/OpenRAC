// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Sharper pictures of parts of the 2D layer's textures (sharp_cells.h).

#include "sharp_cells.h"

#include <algorithm>
#include <array>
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

// The owners' pages, set from the game's thread and read by the 2D layer's.
struct State {
    std::mutex lock;
    // The built-ins' first, then the mods' in the order they first set pages.
    std::vector<Owned> owners;
};

State& state() {
    static State s;

    return s;
}

// A rectangle of texels, from (x0, y0) to before (x1, y1).
struct Box {
    int x0 = 0;
    int y0 = 0;
    int x1 = 0;
    int y1 = 0;
};

// A part of an atlas, its last column and row inside it, that a read is clamped to.
struct Part {
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;
};

// A picture's texels by pointer, read.
struct View {
    int width = 0;
    int height = 0;
    const std::uint8_t* texels = nullptr;
};

// The index of texel (x, y) of a picture `width` wide.
std::size_t texel_index(int x, int y, int width) {
    return static_cast<std::size_t>(y) * static_cast<std::size_t>(width)
           + static_cast<std::size_t>(x);
}

// The offset of texel (x, y) of an RGBA picture `width` wide, in bytes.
std::size_t texel_offset(int x, int y, int width) {
    return texel_index(x, y, width) * 4;
}

// The owners' page lists, copied under the lock so that they are matched without it.
std::vector<std::shared_ptr<const std::vector<Page>>> owned_pages() {
    State& s = state();
    std::vector<std::shared_ptr<const std::vector<Page>>> owned;
    const std::lock_guard guard(s.lock);

    owned.reserve(s.owners.size());

    // Copy each owner's list.
    for (const Owned& o : s.owners) {
        owned.push_back(o.pages);
    }

    return owned;
}

// Whether the cell lies inside the texture and its RGB picture is the texture's there.
bool cell_matches(const Cell& c, int width, int height, const std::uint8_t* rgba) {
    // A cell out of the texture or with the wrong number of bytes never matches.
    if (c.x < 0 || c.y < 0 || c.x + c.w > width || c.y + c.h > height
        || c.rgb.size() != static_cast<std::size_t>(c.w) * static_cast<std::size_t>(c.h) * 3) {
        return false;
    }

    // Compare the cell's colours with the texture's, texel by texel.
    for (int y = 0; y < c.h; ++y) {
        // Walk the texels of this row of the cell.
        for (int x = 0; x < c.w; ++x) {
            const std::uint8_t* t = rgba + texel_offset(c.x + x, c.y + y, width);
            const std::uint8_t* want = c.rgb.data() + texel_index(x, y, c.w) * 3;

            // One colour that differs means this is another texture; alpha is not compared.
            if (t[0] != want[0] || t[1] != want[1] || t[2] != want[2]) {
                return false;
            }
        }
    }

    return true;
}

bool matches(const Page& page, int width, int height, const std::uint8_t* rgba) {
    // A page made for another size, or with no cells, cannot match.
    if (page.width != width || page.height != height || page.cells.empty()) {
        return false;
    }

    // Every cell must lie inside the texture and hold its whole RGB picture.
    return std::all_of(page.cells.begin(), page.cells.end(), [&](const Cell& c) {
        return cell_matches(c, width, height, rgba);
    });
}

// The page's cells' own pictures put in `out`, the texture `s` times as big.
void draw_cells(const Page& page, int s, Picture& out) {
    // Draw each cell that has its sharp picture.
    for (const Cell& c : page.cells) {
        // A cell whose sharp picture is the wrong size is left as the scaled texture shows it.
        if (c.sharp.size()
            != static_cast<std::size_t>(c.w) * static_cast<std::size_t>(s)
                   * static_cast<std::size_t>(c.h) * static_cast<std::size_t>(s) * 3) {
            continue;
        }

        // Copy the cell's sharp picture over its place, `s` times as big.
        for (int y = 0; y < c.h * s; ++y) {
            // Walk the texels of this row.
            for (int x = 0; x < c.w * s; ++x) {
                const std::uint8_t* from = c.sharp.data() + texel_index(x, y, c.w * s) * 3;

                std::uint8_t* o =
                    out.pixels.data() + texel_offset(c.x * s + x, c.y * s + y, out.width);

                o[0] = from[0];
                o[1] = from[1];
                o[2] = from[2];
            }
        }
    }
}

// Whether `part` of the atlas has a texel with any opacity.
bool any_texel(const std::uint8_t* atlas, int atlas_width, Box part) {
    // Walk the part's rows, stopping at the first texel with any alpha.
    for (int y = part.y0; y < part.y1; ++y) {
        // Walk the texels of this row.
        for (int x = part.x0; x < part.x1; ++x) {
            // Any opacity at all counts: a faint pixel is still the pack's.
            if (atlas[texel_offset(x, y, atlas_width) + 3] != 0) {
                return true;
            }
        }
    }

    return false;
}

// Makes the texels of `box` of `rgba` (`width` wide) clear and black.
void clear(std::uint8_t* rgba, int width, Box box) {
    // Clear the rectangle one row at a time.
    for (int y = box.y0; y < box.y1; ++y) {
        std::fill_n(
            rgba + texel_offset(box.x0, y, width),
            static_cast<std::size_t>(std::max(box.x1 - box.x0, 0)) * 4,
            std::uint8_t{0}
        );
    }
}

// Each output texel's two source texels along one side and the weight of the second, in 1/256ths.
struct Taps {
    std::vector<int> first;
    std::vector<int> second;
    std::vector<int> weight;
};

// The taps of a side of `size` texels scaled to `out`, `s` times as many.
Taps scale_taps(int size, int out, int s) {
    Taps taps;

    taps.first.resize(static_cast<std::size_t>(out));
    taps.second.resize(static_cast<std::size_t>(out));
    taps.weight.resize(static_cast<std::size_t>(out));

    // Each output texel's two source texels and the weight of the second, in 1/256ths.
    for (int i = 0; i < out; ++i) {
        const float at = (static_cast<float>(i) + 0.5f) / static_cast<float>(s) - 0.5f;
        const int lo = static_cast<int>(std::floor(at));

        taps.first[static_cast<std::size_t>(i)] = std::clamp(lo, 0, size - 1);
        taps.second[static_cast<std::size_t>(i)] = std::clamp(lo + 1, 0, size - 1);
        taps.weight[static_cast<std::size_t>(i)] =
            static_cast<int>(std::lround((at - static_cast<float>(lo)) * 256.0f));
    }

    return taps;
}

// Every texel of `texture` scaled up into `out` as the GPU's linear filter reads it, so the rest
// of the texture looks as it did.
void scale_bilinear(const View& texture, int s, Picture& out) {
    const Taps across = scale_taps(texture.width, out.width, s);
    const Taps down = scale_taps(texture.height, out.height, s);

    const auto at = [&](int x, int y) {
        return texture.texels + texel_offset(x, y, texture.width);
    };
    std::uint8_t* o = out.pixels.data();

    // Scale the whole texture with the bilinear taps worked out above.
    for (int y = 0; y < out.height; ++y) {
        const auto row = static_cast<std::size_t>(y);
        const int ty = down.weight[row];

        // Walk the texels of this output row.
        for (int x = 0; x < out.width; ++x, o += 4) {
            const auto column = static_cast<std::size_t>(x);
            const int tx = across.weight[column];

            const std::uint8_t* a = at(across.first[column], down.first[row]);
            const std::uint8_t* b = at(across.second[column], down.first[row]);
            const std::uint8_t* c = at(across.first[column], down.second[row]);
            const std::uint8_t* d = at(across.second[column], down.second[row]);

            // Mix the four source texels for each channel, then round the 16.16 result.
            for (int k = 0; k < 4; ++k) {
                const int top = a[k] * (256 - tx) + b[k] * tx;
                const int bottom = c[k] * (256 - tx) + d[k] * tx;

                o[k] = static_cast<std::uint8_t>((top * (256 - ty) + bottom * ty + 32768) >> 16);
            }
        }
    }
}

// The cells of a matching page put back as the game made them, into `game`, and noted in `cells`.
void put_back_cells(
    const Page& page, int width, std::vector<std::uint8_t>& game, std::vector<Found>& cells
) {
    // Put each cell's game texels back and note the cell.
    for (const Cell& c : page.cells) {
        // Copy the cell's game texels row by row.
        for (int y = 0; y < c.h; ++y) {
            std::copy_n(
                c.game.data() + texel_offset(0, y, c.w),
                static_cast<std::size_t>(c.w) * 4,
                game.data() + texel_offset(c.x, c.y + y, width)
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
             page.font,
             page.old,
             c.white,
             c.edge}
        );
    }
}

// A texel of `view` at (x, y) clamped into `part`, channel `ch`.
double clamped_texel(const View& view, const Part& part, int x, int y, int ch) {
    x = std::clamp(x, part.left, part.right);
    y = std::clamp(y, part.top, part.bottom);
    return view.texels[texel_offset(x, y, view.width) + static_cast<std::size_t>(ch)];
}

// `view` read smoothly at (fx, fy) (texel centres at whole numbers) within `part`, channel `ch`.
double read_smooth(const View& view, const Part& part, double fx, double fy, int ch) {
    const int x = static_cast<int>(std::floor(fx));
    const int y = static_cast<int>(std::floor(fy));
    const double wx = fx - x;
    const double wy = fy - y;

    const double upper = clamped_texel(view, part, x, y, ch) * (1 - wx)
                         + clamped_texel(view, part, x + 1, y, ch) * wx;
    const double lower = clamped_texel(view, part, x, y + 1, ch) * (1 - wx)
                         + clamped_texel(view, part, x + 1, y + 1, ch) * wx;

    return upper * (1 - wy) + lower * wy;
}

// Lays `src`, a glyph's colour with alpha as the GS reads it (0x80 opaque), over the texel `o`.
void lay_over(const std::array<double, 4>& src, std::uint8_t* o) {
    // Alpha as the GS reads it, as in every texture here: 0x80 is opaque.
    const double alpha = std::min(src[3], 128.0);
    const double a = alpha / 128.0;

    // Lay the colour over the texel by the glyph's alpha.
    for (int ch = 0; ch < 3; ++ch) {
        o[ch] = static_cast<std::uint8_t>(std::lround(src[ch] * a + o[ch] * (1 - a)));
    }

    o[3] = static_cast<std::uint8_t>(std::lround(alpha + o[3] * (1 - a)));
}

// A picture's texels by pointer, written.
struct Target {
    int width = 0;
    int height = 0;
    std::uint8_t* texels = nullptr;
};

// A view of a picture's texels.
View view_of(const Picture& p) {
    return {p.width, p.height, p.pixels.data()};
}

// A glyph's place in a picture of its cell, `scale` times as big: its top left and size, and the
// texels it covers.
struct Place {
    double x = 0.0;
    double y = 0.0;
    double w = 0.0;
    double h = 0.0;
    Box box;
};

// Where `g` goes in `out`.
Place place_of(const Glyph& g, double scale, const Target& out) {
    Place at{g.x * scale, g.y * scale, g.w * scale, g.h * scale, {}};

    at.box =
        {std::max(static_cast<int>(std::floor(at.x)), 0),
         std::max(static_cast<int>(std::floor(at.y)), 0),
         std::min(static_cast<int>(std::ceil(at.x + at.w)), out.width),
         std::min(static_cast<int>(std::ceil(at.y + at.h)), out.height)};

    return at;
}

// Glyph `g` drawn from `area` of an atlas that is `width` texels wide, as the pack's picture
// `atlas` has it. False, and nothing drawn, when the pack left it fully clear.
bool draw_packed_glyph(
    const Glyph& g, double scale, Area area, int width, const Picture& atlas, const Target& out
) {
    const Place at = place_of(g, scale, out);

    // A glyph or atlas part of no size has nothing to draw.
    if (at.w <= 0.0 || at.h <= 0.0 || area.w <= 0 || area.h <= 0 || width <= 0 || atlas.width <= 0
        || atlas.height <= 0) {
        return false;
    }

    // The pack's texels an atlas texel, and the part in them.
    const double k = static_cast<double>(atlas.width) / width;
    const double sx = area.x * k;
    const double sy = area.y * k;
    const double sw = area.w * k;
    const double sh = area.h * k;

    // The part's own texels only, so a neighbour in the atlas never shows at its edge.
    Part part;

    part.left = std::clamp(static_cast<int>(sx), 0, atlas.width - 1);
    part.top = std::clamp(static_cast<int>(sy), 0, atlas.height - 1);
    part.right = std::clamp(static_cast<int>(std::ceil(sx + sw)) - 1, part.left, atlas.width - 1);
    part.bottom = std::clamp(static_cast<int>(std::ceil(sy + sh)) - 1, part.top, atlas.height - 1);

    // A clear part is one the pack leaves out.
    if (!any_texel(
            atlas.pixels.data(), atlas.width, {part.left, part.top, part.right + 1, part.bottom + 1}
        )) {
        return false;
    }

    // A pack's own key takes the place whole, so its shape can be smaller than the game's.
    if (g.replaces) {
        clear(out.texels, out.width, at.box);
    }

    // Walk the output rows the glyph covers.
    for (int y = at.box.y0; y < at.box.y1; ++y) {
        const double fy = sy + (y + 0.5 - at.y) * sh / at.h - 0.5;

        // Walk the texels of this output row.
        for (int x = at.box.x0; x < at.box.x1; ++x) {
            const double fx = sx + (x + 0.5 - at.x) * sw / at.w - 0.5;
            std::array<double, 4> src{};

            // Read the atlas bilinearly, per channel.
            for (int ch = 0; ch < 4; ++ch) {
                src[static_cast<std::size_t>(ch)] = read_smooth(view_of(atlas), part, fx, fy, ch);
            }

            lay_over(src, out.texels + texel_offset(x, y, out.width));
        }
    }

    return true;
}

// A glyph's square read from a picture that has its cell: the cell and its copies, the picture's
// texels a font texel, and the brightest its colours are in the game's font.
struct InkSource {
    FontGlyph glyph;
    View picture;
    double k = 1.0;
    double bright = 255.0;
};

// A glyph at a point of its square: how much it covers there, and its colour, 1 the game's white.
struct Ink {
    double cover = 0.0;
    std::array<double, 3> colour{};
};

// One copy of a glyph, moved down by `down`, read smoothly at (u, v) of its square; clear outside
// its cell.
Ink read_copy(const InkSource& from, double u, double v, int down) {
    const FontGlyph& g = from.glyph;
    const double fx = (g.fx + (g.mirror ? g.fw - u : u)) * from.k - 0.5;
    const double fy = (g.fy + v - down) * from.k - 0.5;
    const int x0 = static_cast<int>(std::floor(fx));
    const int y0 = static_cast<int>(std::floor(fy));
    Ink out;

    // The two rows around the point.
    for (int y = y0; y <= y0 + 1; ++y) {
        // The two texels around it on the row.
        for (int x = x0; x <= x0 + 1; ++x) {
            // Another glyph's texels, or none.
            if (x < g.fx * from.k || x >= (g.fx + g.fw) * from.k || y < g.fy * from.k
                || y >= (g.fy + g.fh) * from.k || x >= from.picture.width
                || y >= from.picture.height) {
                continue;
            }

            const std::uint8_t* t = from.picture.texels + texel_offset(x, y, from.picture.width);

            // The texel's share by its distance, and its opacity (0x80 opaque).
            const double cover = (1.0 - std::abs(fx - x)) * (1.0 - std::abs(fy - y))
                                 * std::min<int>(t[3], 128) / 128.0;

            out.cover += cover;

            // A clear texel's colour counts for nothing.
            for (std::size_t ch = 0; ch < 3; ++ch) {
                out.colour[ch] += cover * t[ch] / from.bright;
            }
        }
    }

    // The colour alone, brighter than the game's white only up to it.
    for (double& ch : out.colour) {
        ch = out.cover > 0.0 ? std::min(ch / out.cover, 1.0) : 0.0;
    }

    return out;
}

// A glyph at (u, v) of its square: the stronger of its two copies. With `sharpness`, its edge (half
// covered) is one pixel wide, for a square drawn at that many pixels a texel.
Ink read_ink(const InkSource& from, double u, double v, double sharpness) {
    Ink ink = read_copy(from, u, v, from.glyph.first);

    // Drawn twice: the copy that covers the point more.
    if (from.glyph.second != from.glyph.first) {
        const Ink second = read_copy(from, u, v, from.glyph.second);

        ink = second.cover > ink.cover ? second : ink;
    }

    // The game's own texels are too few for a big screen: their edge is drawn sharp, all white.
    if (sharpness > 0.0) {
        ink.colour = {1.0, 1.0, 1.0};
        ink.cover = std::clamp((ink.cover - 0.5) * sharpness + 0.5, 0.0, 1.0);
    }

    return ink;
}

// Glyph `g` drawn from its square in `from`, in the cell's white, with its grey edge one font texel
// to the right. `sharp`: from the game's own texels, as the sharper picture draws them.
void draw_ink_glyph(
    const Found& c, const Glyph& g, const InkSource& from, bool sharp, const Target& out
) {
    const Place at = place_of(g, c.scale, out);

    // A glyph of no size has nothing to draw.
    if (at.w <= 0.0 || at.h <= 0.0) {
        return;
    }

    const double sharpness = sharp ? std::max(at.w / kGlyphSide, 1.0) : 0.0;

    // Walk the output rows the glyph covers.
    for (int y = at.box.y0; y < at.box.y1; ++y) {
        const double v = (y + 0.5 - at.y) * kGlyphSide / at.h;

        // Walk the texels of this output row.
        for (int x = at.box.x0; x < at.box.x1; ++x) {
            const double u = (x + 0.5 - at.x) * kGlyphSide / at.w;
            const Ink white = read_ink(from, u, v, sharpness);
            const Ink edge = read_ink(from, u - 1.0, v, sharpness);
            const double under = edge.cover * (1.0 - white.cover);
            const double cover = white.cover + under;

            // Neither the glyph nor its edge is here.
            if (cover <= 0.0) {
                continue;
            }

            std::array<double, 4> src{};

            // The glyph over its edge, each in its colour.
            for (std::size_t ch = 0; ch < 3; ++ch) {
                src[ch] = (c.white[ch] * white.colour[ch] * white.cover
                           + c.edge[ch] * edge.colour[ch] * under)
                          / cover;
            }

            // Alpha 128 is opaque, as the GS reads it.
            src[3] = cover * 128.0;
            lay_over(src, out.texels + texel_offset(x, y, out.width));
        }
    }
}

// The brightest channel of the half opaque texels of `g` in the game's font: what its white is
// there.
double brightest(const GlyphFont& font, const FontGlyph& g) {
    int best = 1;

    // The glyph's rows inside the font.
    for (int y = std::max(g.fy, 0); y < std::min(g.fy + g.fh, font.height); ++y) {
        // Across the row.
        for (int x = std::max(g.fx, 0); x < std::min(g.fx + g.fw, font.width); ++x) {
            const std::uint8_t* t = font.rgba.data() + texel_offset(x, y, font.width);

            // Its body, not its soft rim (0x40: half opaque).
            if (t[3] >= 0x40) {
                best = std::max({best, int{t[0]}, int{t[1]}, int{t[2]}});
            }
        }
    }

    return best;
}

// Font glyph `g` drawn from the pack's picture of its font, or without one sharp from the game's.
void draw_font_glyph(const Found& c, const Glyph& g, const Picture* font, const Target& out) {
    const GlyphFont& game = *c.font;
    const FontGlyph& glyph = game.glyphs[static_cast<std::size_t>(g.font)];

    // The game's own letters.
    if (font == nullptr || font->width <= 0 || font->height <= 0) {
        draw_ink_glyph(c, g, {glyph, {game.width, game.height, game.rgba.data()}}, true, out);
        return;
    }

    const double k = static_cast<double>(font->width) / game.width;

    draw_ink_glyph(c, g, {glyph, view_of(*font), k, brightest(game, glyph)}, false, out);
}

// Atlas glyph `g` drawn sharp from the atlas a dump shows: its white, with its edge drawn anew.
void draw_shown_glyph(const Found& c, const Glyph& g, const Target& out) {
    Picture white{g.aw, g.ah, {}};

    white.pixels.resize(static_cast<std::size_t>(g.aw) * static_cast<std::size_t>(g.ah) * 4);

    // The square's rows.
    for (int y = 0; y < g.ah; ++y) {
        // Across the row.
        for (int x = 0; x < g.aw; ++x) {
            const std::uint8_t* t =
                c.shown->pixels.data() + texel_offset(g.ax + x, g.ay + y, c.shown->width);

            // White is 255; the edge is grey.
            if (t[0] == 255) {
                std::copy_n(t, 4, white.pixels.data() + texel_offset(x, y, g.aw));
            }
        }
    }

    draw_ink_glyph(c, g, {{0, 0, g.aw, g.ah}, view_of(white)}, true, out);
}

// What the cell's sharper picture draws on its blank one, copied into `out`, a picture of the cell
// at the same size.
void draw_inked(const Found& c, const Target& out) {
    const std::size_t texels =
        static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height);

    // Only pictures of one size have the same texels.
    if (c.sharp.size() != texels * 3 || c.blank.size() != texels * 3) {
        return;
    }

    // Every texel of the cell.
    for (std::size_t i = 0; i < texels; ++i) {
        const std::uint8_t* from = c.sharp.data() + i * 3;

        // A texel the letters change.
        if (!std::equal(from, from + 3, c.blank.data() + i * 3)) {
            std::copy_n(from, 3, out.texels + i * 4);
            // Alpha 0x80 is opaque, as the GS reads it.
            out.texels[i * 4 + 3] = 0x80;
        }
    }
}

// Whether glyph `g`'s square is the same in the pack's picture `atlas` as in `dump`, a dump's: a
// picture of another size never is.
bool same_square(const Glyph& g, const Picture& atlas, const Picture* dump) {
    // Only pictures of one size, with the square inside, have the same texels.
    if (dump == nullptr || atlas.width != dump->width || atlas.height != dump->height
        || g.ax + g.aw > atlas.width || g.ay + g.ah > atlas.height) {
        return false;
    }

    // The square's rows.
    for (int y = g.ay; y < g.ay + g.ah; ++y) {
        // Across the row.
        for (int x = g.ax; x < g.ax + g.aw; ++x) {
            const std::uint8_t* have = atlas.pixels.data() + texel_offset(x, y, atlas.width);
            const std::uint8_t* dumped = dump->pixels.data() + texel_offset(x, y, atlas.width);

            // A clear texel's colour does not show, so only its opacity counts.
            if (have[3] != dumped[3] || (have[3] != 0 && !std::equal(have, have + 3, dumped))) {
                return false;
            }
        }
    }

    return true;
}

// Whether the pack's picture `atlas` has glyph `g` as it was dumped: as a dump shows it now, or as
// the atlas has it, which older dumps show.
bool unchanged(const Found& c, const Glyph& g, const Picture& atlas) {
    return same_square(g, atlas, c.shown.get()) || same_square(g, atlas, c.atlas.get());
}

// Glyph `g` as the pack's picture of the atlas has it, or without one of the older atlas. False,
// and nothing drawn, when the pack leaves it out or as it was dumped.
bool draw_from_atlas(const Found& c, const Glyph& g, const PackPictures& pack, const Target& out) {
    // The atlas's picture is the only one read when the pack has it.
    if (pack.atlas != nullptr) {
        return c.atlas != nullptr && !unchanged(c, g, *pack.atlas)
               && draw_packed_glyph(
                   g, c.scale, {g.ax, g.ay, g.aw, g.ah}, c.atlas->width, *pack.atlas, out
               );
    }

    return pack.old != nullptr && draw_packed_glyph(g, c.scale, g.old, c.old.width, *pack.old, out);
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
    State& s = state();
    const std::lock_guard guard(s.lock);

    const auto found = std::find_if(s.owners.begin(), s.owners.end(), [&](const Owned& o) {
        return o.owner == owner;
    });

    // An owner already known has its pages replaced, or is removed when it sets none.
    if (found != s.owners.end()) {
        old = std::move(found->pages);

        // New pages take the old ones' place; none removes the owner.
        if (kept) {
            found->pages = std::move(kept);
        } else {
            s.owners.erase(found);
        }
    } else if (kept) {
        s.owners.insert(owner == kBuiltIn ? s.owners.begin() : s.owners.end(), {owner, kept});
    }
}

void set(std::vector<Page> pages) {
    set(kBuiltIn, std::move(pages));
}

bool picture(int width, int height, const std::uint8_t* rgba, Picture& out) {
    const auto owned = owned_pages();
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
    scale_bilinear({width, height, rgba}, s, out);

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
    const auto owned = owned_pages();

    cells.clear();

    // Put back the game's own texels under every matching page's cells.
    for (const auto& pages : owned) {
        // Walk this owner's pages in order.
        for (const Page& page : *pages) {
            const bool known = std::all_of(page.cells.begin(), page.cells.end(), [](const Cell& c) {
                return c.game.size()
                       == static_cast<std::size_t>(c.w) * static_cast<std::size_t>(c.h) * 4;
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

            put_back_cells(page, width, game, cells);
        }
    }

    return !cells.empty();
}

void draw_glyphs(
    const Found& c, const PackPictures& pack, int width, int height, std::uint8_t* rgba
) {
    const Target out{width, height, rgba};

    // Each glyph, first drawn first.
    for (const Glyph& g : c.glyphs) {
        // The letters no pack draws.
        if (g.inked) {
            draw_inked(c, out);
            continue;
        }

        // As the pack's atlas has it; a key's own picture it leaves out is the game's.
        if (draw_from_atlas(c, g, pack, out) || g.replaces) {
            continue;
        }

        // From the game's font, or as the dump's atlas has it.
        if (c.font != nullptr && g.font >= 0
            && static_cast<std::size_t>(g.font) < c.font->glyphs.size()) {
            draw_font_glyph(c, g, pack.font, out);
        } else if (c.shown != nullptr && g.aw > 0 && g.ax + g.aw <= c.shown->width
                   && g.ay + g.ah <= c.shown->height) {
            // A square inside the atlas.
            draw_shown_glyph(c, g, out);
        }
    }
}

}  // namespace openrac::renderer::sharp_cells
