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

// An area of an atlas, in atlas texels.
struct Area {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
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
             page.font}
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

// Glyph `g` drawn from its part of the atlas (`k` atlas texels an atlas pixel), scaled `scale`
// times to its place in `out`.
void draw_glyph(const Glyph& g, double k, double scale, const View& atlas, const Target& out) {
    const double sx = g.ax * k;
    const double sy = g.ay * k;
    const double sw = g.aw * k;
    const double sh = g.ah * k;
    const double dx = g.x * scale;
    const double dy = g.y * scale;
    const double dw = g.w * scale;
    const double dh = g.h * scale;

    // A glyph or atlas part of no size has nothing to draw.
    if (dw <= 0.0 || dh <= 0.0 || sw <= 0.0 || sh <= 0.0) {
        return;
    }

    // The part's own texels only, so a neighbour in the atlas never shows at its edge.
    Part part;

    part.left = std::clamp(static_cast<int>(sx), 0, atlas.width - 1);
    part.top = std::clamp(static_cast<int>(sy), 0, atlas.height - 1);
    part.right = std::clamp(static_cast<int>(std::ceil(sx + sw)) - 1, part.left, atlas.width - 1);
    part.bottom = std::clamp(static_cast<int>(std::ceil(sy + sh)) - 1, part.top, atlas.height - 1);
    const Box place{
        std::max(static_cast<int>(std::floor(dx)), 0),
        std::max(static_cast<int>(std::floor(dy)), 0),
        std::min(static_cast<int>(std::ceil(dx + dw)), out.width),
        std::min(static_cast<int>(std::ceil(dy + dh)), out.height)
    };

    // A pack's own key takes the place whole, so its shape can be smaller than the game's.
    if (g.replaces
        && any_texel(
            atlas.texels, atlas.width, {part.left, part.top, part.right + 1, part.bottom + 1}
        )) {
        clear(out.texels, out.width, place);
    }

    // Walk the output rows the glyph covers.
    for (int y = place.y0; y < place.y1; ++y) {
        const double fy = sy + (y + 0.5 - dy) * sh / dh - 0.5;

        // Walk the texels of this output row.
        for (int x = place.x0; x < place.x1; ++x) {
            const double fx = sx + (x + 0.5 - dx) * sw / dw - 0.5;
            std::array<double, 4> src{};

            // Read the atlas bilinearly, per channel.
            for (int ch = 0; ch < 4; ++ch) {
                src[static_cast<std::size_t>(ch)] = read_smooth(atlas, part, fx, fy, ch);
            }

            lay_over(src, out.texels + texel_offset(x, y, out.width));
        }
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

// NOLINTNEXTLINE(readability-function-size): public API with seven inputs, kept for its callers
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
        draw_glyph(g, k, scale, {atlas_width, atlas_height, atlas}, {width, height, rgba});
    }
}

namespace {

// The box of `out` that atlas area `a` covers, `k` out texels an atlas pixel.
Box out_box(const Picture& out, double k, Area a) {
    return {
        std::clamp(static_cast<int>(std::lround(a.x * k)), 0, out.width),
        std::clamp(static_cast<int>(std::lround(a.y * k)), 0, out.height),
        std::clamp(static_cast<int>(std::lround((a.x + a.w) * k)), 0, out.width),
        std::clamp(static_cast<int>(std::lround((a.y + a.h) * k)), 0, out.height)
    };
}

// Whether a box of `out` is fully clear.
bool box_clear(const Picture& out, Box b) {
    return b.x1 <= b.x0 || b.y1 <= b.y0 || !any_texel(out.pixels.data(), out.width, b);
}

// A view of a picture's texels.
View view_of(const Picture& p) {
    return {p.width, p.height, p.pixels.data()};
}

// A font glyph's cell read from the font picture: its part of the picture, and the scale.
struct FontRead {
    const FontGlyph& g;
    View font;
    Part part;
    double kf;  // font picture texels a font texel
};

// How much of the glyph's cell covers the font point (at, v): mirrored, and the strongest of its
// two copies, each moved down by its own amount (0..1).
double font_cover(const FontRead& r, double at, double v) {
    const FontGlyph& g = r.g;
    const double from = g.mirror ? 2.0 * g.fx + g.fw - at : at;
    double a = 0.0;

    // Take the strongest of the two copies of the glyph, each moved down by its own amount.
    for (const int down : {g.first, g.second}) {
        a = std::max(a, read_smooth(r.font, r.part, from * r.kf - 0.5, (v - down) * r.kf - 0.5, 3));
    }

    return std::min(a, 128.0) / 128.0;
}

// The square `g` of the atlas drawn from the font picture `font`: white where the glyph is, with
// a grey edge one font texel to the right, as the keys' glyphs look (alpha 0x80 opaque).
void draw_font_glyph(const FontGlyph& g, int font_width, const Picture& font, Picture& out, Box b) {
    const double kf = static_cast<double>(font.width) / font_width;

    const Part part{
        static_cast<int>(g.fx * kf),
        static_cast<int>(g.fy * kf),
        std::min(static_cast<int>((g.fx + g.fw) * kf), font.width) - 1,
        std::min(static_cast<int>((g.fy + g.fh) * kf), font.height) - 1
    };
    const FontRead read{g, view_of(font), part, kf};

    // Walk the output rows of the glyph's square.
    for (int y = b.y0; y < b.y1; ++y) {
        // The point in the font's texels.
        const double v = g.fy + (y + 0.5 - b.y0) * g.fh / (b.y1 - b.y0);

        // Walk the texels of this output row.
        for (int x = b.x0; x < b.x1; ++x) {
            const double u = g.fx + (x + 0.5 - b.x0) * g.fw / (b.x1 - b.x0);
            const double white = font_cover(read, u, v);
            const double edge = font_cover(read, u - 1.0, v) * (1.0 - white);
            const double alpha = white + edge;

            std::uint8_t* o = out.pixels.data() + texel_offset(x, y, out.width);
            const double shade = alpha > 0.0 ? (255.0 * white + 128.0 * edge) / alpha : 0.0;

            o[0] = o[1] = o[2] = static_cast<std::uint8_t>(std::lround(shade));
            o[3] = static_cast<std::uint8_t>(std::lround(alpha * 128.0));
        }
    }
}

// The atlas area `a`, as box `b` of `out`, drawn from the same place of `from` (a picture of the
// atlas at any size, `kf` of its pixels an atlas pixel).
void copy_box(const Picture& from, double kf, Area a, Picture& out, Box b) {
    Part part;

    part.left = std::clamp(static_cast<int>(a.x * kf), 0, from.width - 1);
    part.top = std::clamp(static_cast<int>(a.y * kf), 0, from.height - 1);
    part.right =
        std::clamp(static_cast<int>(std::ceil((a.x + a.w) * kf)) - 1, part.left, from.width - 1);
    part.bottom =
        std::clamp(static_cast<int>(std::ceil((a.y + a.h) * kf)) - 1, part.top, from.height - 1);
    const View view = view_of(from);

    // Walk the output rows of the box.
    for (int y = b.y0; y < b.y1; ++y) {
        const double fy = (a.y + (y + 0.5 - b.y0) * a.h / (b.y1 - b.y0)) * kf - 0.5;

        // Walk the texels of this output row.
        for (int x = b.x0; x < b.x1; ++x) {
            const double fx = (a.x + (x + 0.5 - b.x0) * a.w / (b.x1 - b.x0)) * kf - 0.5;
            std::uint8_t* o = out.pixels.data() + texel_offset(x, y, out.width);

            // Read each channel bilinearly inside the source part.
            for (int ch = 0; ch < 4; ++ch) {
                o[ch] = static_cast<std::uint8_t>(std::lround(read_smooth(view, part, fx, fy, ch)));
            }
        }
    }
}

// The packed atlas's scale over the game's atlas: as large as the pack's atlas, and enough for
// the pack's font's first glyph at the font's own size; 1 to 16.
double atlas_scale(const Found& c, const Picture* packed, const Picture* font) {
    double k = packed != nullptr ? static_cast<double>(packed->width) / c.atlas->width : 1.0;

    // With a pack font, the scale also fits its first glyph at the font's own size.
    if (font != nullptr && c.font != nullptr && c.font->width > 0 && !c.font->glyphs.empty()) {
        const FontGlyph& g = c.font->glyphs.front();
        const double font_k = static_cast<double>(font->width) / c.font->width;

        k = std::max(k, font_k * g.fw / std::max(g.aw, 1));
    }

    return std::clamp(k, 1.0, 16.0);
}

// The font's glyphs the pack's atlas leaves out, drawn from the pack's font.
void draw_font_glyphs(const GlyphFont& glyphs, const Picture& font, double k, Picture& out) {
    // Draw from the font each glyph the pack's atlas left empty.
    for (const FontGlyph& g : glyphs.glyphs) {
        const Box b = out_box(out, k, {g.ax, g.ay, g.aw, g.ah});

        // A glyph the pack's atlas already draws is left as it is.
        if (box_clear(out, b)) {
            draw_font_glyph(g, glyphs.width, font, out, b);
        }
    }
}

// The cells' glyphs the pack leaves out, as the dump shows them (`shown`, `ks` of its pixels an
// atlas pixel); a plate stays clear, so the game's shows.
void draw_shown_glyphs(
    const std::vector<Found>& cells, const Picture& shown, double ks, double k, Picture& out
) {
    // Walk every cell's glyphs.
    for (const Found& cell : cells) {
        // Walk this cell's glyphs.
        for (const Glyph& g : cell.glyphs) {
            const Area area{g.ax, g.ay, g.aw, g.ah};
            const Box b = out_box(out, k, area);

            // A part that replaces its place, or one already drawn, is left as it is.
            if (!g.replaces && box_clear(out, b)) {
                copy_box(shown, ks, area, out, b);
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

    const int base_w = c.atlas->width;
    const int base_h = c.atlas->height;
    const double k = atlas_scale(c, packed, font);

    out.width = static_cast<int>(std::lround(base_w * k));
    out.height = static_cast<int>(std::lround(base_h * k));
    out.pixels
        .assign(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height) * 4, 0);

    // The pack's own atlas first.
    if (packed != nullptr && packed->width > 0 && packed->height > 0) {
        copy_box(
            *packed,
            static_cast<double>(packed->width) / base_w,
            {0, 0, base_w, base_h},
            out,
            {0, 0, out.width, out.height}
        );
    }

    // The font's glyphs the pack's atlas leaves out, from the pack's font.
    if (font != nullptr && c.font != nullptr && font->width > 0 && font->height > 0) {
        draw_font_glyphs(*c.font, *font, k, out);
    }

    // The rest it leaves out as the dump shows them.
    if (c.shown != nullptr && c.shown->width > 0) {
        draw_shown_glyphs(cells, *c.shown, static_cast<double>(c.shown->width) / base_w, k, out);
    }

    return true;
}

}  // namespace openrac::renderer::sharp_cells
