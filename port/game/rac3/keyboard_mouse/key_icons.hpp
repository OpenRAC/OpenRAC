// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Up Your Arsenal's button icons as the player's keys (key_prompts.h, fonts with a glyph table).
// Each of the game's two fonts keeps its glyphs in images of 4 bits a texel, with a table that
// says where each glyph is (func_0038DE18 registers it). The shoulder keys go over the game's own
// tabs; the round buttons and the sticks into clear space of the same image, their glyphs pointed
// there and drawn with L1's palette. The first font has no room there for the sticks: those keys go
// over the game's sticks in the font's 8-bit image. The glyphs keep their size, so text is laid out
// as the game lays it out. The images and the glyphs' places are kept and put back on the gamepad.

#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "game/common/key_prompts.h"
#include "openrac/mod.hpp"

namespace kbm3 {

namespace kp = openrac::key_prompts;

// A glyph of a font's table: two words (seen in game code: func_0038DE18 and the prints).
struct GlyphEntry {
    std::uint32_t w0 = 0;
    std::uint32_t w4 = 0;

    // The font page it is drawn from.
    [[nodiscard]] int page() const { return static_cast<int>(w0 & 0xFu); }

    // Its cell in the page's image, in texels.
    [[nodiscard]] kp::Rect rect() const {
        return {
            static_cast<int>((w0 >> 16) & 0x1FFu),
            static_cast<int>(w4 & 0x1FFu),
            static_cast<int>((w4 >> 23) & 0x3Fu),
            static_cast<int>((w4 >> 17) & 0x3Fu)
        };
    }

    // How far down it is drawn, in texels.
    [[nodiscard]] int down() const {
        return static_cast<int>(static_cast<std::int8_t>((w4 >> 9) & 0xFFu));
    }
};

// The bits of a glyph's words that say where it is drawn from: its page and u, and its v.
inline constexpr std::uint32_t kPlaceBits0 = 0x01FF000Fu;
inline constexpr std::uint32_t kPlaceBits4 = 0x000001FFu;

// The glyph of each icon cell (key_prompts.h Cell), as the game's texts use them: Cross 0x10,
// Circle 0x11, Triangle 0x12, Square 0x13, L1 0x14, R1 0x15, L2 0x16, R2 0x17, the left stick
// 0x18 and the right one 0x19; and the blank key 0x1A, a tab with no letters.
inline constexpr std::array<std::uint32_t, kp::kCells> kIconGlyphs =
    {0x10, 0x13, 0x12, 0x11, 0x14, 0x16, 0x15, 0x17, 0x18, 0x19};
inline constexpr std::uint32_t kBlankGlyph = 0x1A;
// The images' and palettes' format byte for 4 bits a texel (as ui_adapter.c reads it).
inline constexpr std::uint8_t kFourBits = 0x14;
// The console's 32 MiB of main memory.
inline constexpr std::uint32_t kFontRam = 32u << 20;

// A loaded font: its header and glyph table, and how many glyphs the table has.
struct Font {
    std::uint32_t header = 0;
    std::uint32_t glyphs = 0;
    int count = 0;
};

// A font page: its image (index, texels, size, bits a texel) and its palette.
struct FontPage {
    int image = -1;
    std::uint32_t texels = 0;
    std::uint32_t palette = 0;
    int width = 0;
    int height = 0;
    int bits = 0;
    int colours = 0;  // the palette's: 16, or 256 in CSM1 order
};

// Reads font `i` of the table at `table` (+0 the headers, +8 the glyph tables; func_0038DE18).
// False when it is not loaded or its table is out of range.
inline bool read_font(const openrac::Memory& m, std::uint32_t table, int i, Font& out) {
    const auto at = static_cast<std::uint32_t>(i) * 4u;

    out.header = m.read<std::uint32_t>(table + at);
    out.glyphs = m.read<std::uint32_t>(table + 8u + at);

    // A font not loaded yet has no header or table.
    if (out.header < 0x1000u || out.header >= kFontRam || out.glyphs < 0x1000u
        || out.glyphs >= kFontRam) {
        return false;
    }

    out.count = m.read<std::int32_t>(out.glyphs - 4u);

    // The table counts every glyph up to 'Z' at least, and fits in memory.
    return out.count > 'Z' && out.count < 0x400
           && out.glyphs + static_cast<std::uint32_t>(out.count) * 8u <= kFontRam;
}

// Returns glyph `code` of `f`.
inline GlyphEntry glyph_of(const openrac::Memory& m, const Font& f, std::uint32_t code) {
    return {
        m.read<std::uint32_t>(f.glyphs + code * 8u),
        m.read<std::uint32_t>(f.glyphs + code * 8u + 4u)
    };
}

// Reads page `page` of `f` as ui_adapter.c does (rac3_ui_font_page). False when it is not there.
inline bool page_of(const openrac::Memory& m, const Font& f, int page, FontPage& out) {
    const std::uint32_t h = f.header;
    const unsigned images = m.read<std::uint8_t>(h + 1u);
    const unsigned palettes = m.read<std::uint8_t>(h);
    const auto p = static_cast<std::uint32_t>(page);
    const unsigned j = m.read<std::uint8_t>(h + 0x10u + 2u * p);
    const unsigned k = m.read<std::uint8_t>(h + 0x11u + 2u * p);

    // A page past the header's counts is not there.
    if (page < 0 || page > 15 || j >= images || k >= palettes || j > 15 || k > 15) {
        return false;
    }

    const int log2w = m.read<std::int16_t>(h + 0x50u + 4u * j);
    const int log2h = m.read<std::int16_t>(h + 0x52u + 4u * j);

    // A side above 1024 texels, or a negative one, is a broken header.
    if (log2w < 0 || log2w > 10 || log2h < 0 || log2h > 10) {
        return false;
    }

    out.image = static_cast<int>(j);
    out.texels = h + static_cast<std::uint32_t>(m.read<std::int32_t>(h + 0xD0u + 4u * j));
    out.palette = h + static_cast<std::uint32_t>(m.read<std::int32_t>(h + 0x90u + 4u * k));
    out.width = 1 << log2w;
    out.height = 1 << log2h;
    out.bits = m.read<std::uint8_t>(h + 0x40u + j) == kFourBits ? 4 : 8;
    out.colours = m.read<std::uint8_t>(h + 0x30u + k) == kFourBits ? 16 : 256;

    return out.texels < kFontRam && out.palette < kFontRam;
}

// The rows of image `page.image` the font keeps (up to the next of its images or palettes), at
// most its height; 0 when nothing follows it.
inline int kept_rows(const openrac::Memory& m, const Font& f, const FontPage& page) {
    const unsigned images = m.read<std::uint8_t>(f.header + 1u);
    const unsigned palettes = m.read<std::uint8_t>(f.header);
    const std::uint32_t own = page.texels - f.header;
    std::uint32_t next = 0xFFFFFFFFu;

    // The nearest image or palette after this image ends it.
    for (unsigned i = 0; i < images + palettes && i < 32; ++i) {
        const std::uint32_t field = i < images ? 0xD0u + 4u * i : 0x90u + 4u * (i - images);
        const auto at = static_cast<std::uint32_t>(m.read<std::int32_t>(f.header + field));

        next = at > own ? std::min(next, at) : next;
    }

    // Nothing after it: its end is not known.
    if (next == 0xFFFFFFFFu) {
        return 0;
    }

    const auto bytes = static_cast<std::uint64_t>(next - own);

    return static_cast<int>(std::min<std::uint64_t>(
        bytes * 8u / static_cast<std::uint64_t>(page.bits * page.width),
        static_cast<std::uint64_t>(page.height)
    ));
}

// The images of `f`'s 16 pages, -1 for a page not there; and their palettes.
inline void page_images(const openrac::Memory& m, const Font& f, std::array<FontPage, 16>& out) {
    // Each page, as the header has it.
    for (int p = 0; p < 16; ++p) {
        // A page not there keeps image -1.
        if (!page_of(m, f, p, out[static_cast<std::size_t>(p)])) {
            out[static_cast<std::size_t>(p)] = {};
        }
    }
}

// Puts icon `c`, drawn from `page` at `cell`, into `out` as one of the font's other image: the 8-bit
// one with 256 colours the round buttons and the sticks are in. One image only. The image is the
// font's last and the game keeps no more rows of it than its icons need (seen: 53 of 64, then the
// next font's glyph table), so only the rows down to its lowest icon count.
inline void add_other_cell(
    const openrac::Memory& m, std::size_t c, const FontPage& page, kp::Rect cell, kp::SheetFont& out
) {
    std::uint8_t* texels = m.base() + page.texels;

    // A page not there, not laid out so, or a cell past the image.
    if (page.image < 0 || page.bits != 8 || page.colours != 256 || cell.x + cell.w > page.width
        || cell.y + cell.h > page.height) {
        return;
    }

    int rows = cell.y + cell.h;

    // The icons before it, in the same image.
    for (const kp::OtherCell& o : out.other) {
        // A second image is not painted.
        if (o.texels != nullptr && o.texels != texels) {
            return;
        }

        rows = std::max(rows, o.rows);
    }

    out.other[c] = {texels, page.width, page.height, rows, cell, m.base() + page.palette};

    // Every icon in the image knows its lowest row.
    for (kp::OtherCell& o : out.other) {
        // Only icons in it.
        if (o.texels != nullptr) {
            o.rows = rows;
        }
    }
}

// Font `f` as a sheet the keys are painted into: the image L1 is drawn from, every palette it is
// drawn with and every glyph in it, its blank key, L1, and each icon's cell. `key_page` gets L1's
// page. False when L1 or the blank key is not in a 4-bit image.
inline bool sheet_of(const openrac::Memory& m, const Font& f, kp::SheetFont& out, int& key_page) {
    std::array<FontPage, 16> pages;

    page_images(m, f, pages);
    const GlyphEntry l1 = glyph_of(m, f, kIconGlyphs[kp::L1]);
    const GlyphEntry blank = glyph_of(m, f, kBlankGlyph);
    const FontPage& key = pages[static_cast<std::size_t>(l1.page())];

    key_page = l1.page();

    // L1 and the blank key must be in one 4-bit image.
    if (key.image < 0 || key.bits != 4
        || pages[static_cast<std::size_t>(blank.page())].image != key.image) {
        return false;
    }

    std::uint8_t* base = m.base();

    out.texels = base + key.texels;
    out.width = key.width;
    out.height = key.height;
    out.rows = kept_rows(m, f, key);
    out.key_palette = base + key.palette;
    out.blank = blank.rect();
    out.tab = l1.rect();

    // Every palette the image is drawn with.
    for (const FontPage& p : pages) {
        // Only this image's pages.
        if (p.image == key.image) {
            out.palettes.push_back(base + p.palette);
        }
    }

    // Every glyph in the image keeps its cell.
    for (int g = 0; g < f.count; ++g) {
        const GlyphEntry e = glyph_of(m, f, static_cast<std::uint32_t>(g));
        const kp::Rect r = e.rect();

        // Only a glyph of some size, in this image.
        if (r.w > 0 && r.h > 0 && pages[static_cast<std::size_t>(e.page())].image == key.image) {
            out.used.push_back(r);
        }
    }

    // Each icon: its width, and its own cell when it is in this image.
    for (std::size_t c = 0; c < kIconGlyphs.size(); ++c) {
        const GlyphEntry e = glyph_of(m, f, kIconGlyphs[c]);
        const FontPage& p = pages[static_cast<std::size_t>(e.page())];

        out.width_of[c] = e.rect().w;

        // An icon in another image has no cell here.
        if (p.image == key.image) {
            out.own[c] = e.rect();
            out.own_palette[c] = base + p.palette;
        } else {
            add_other_cell(m, c, p, e.rect(), out);
        }
    }

    return true;
}

// The letters A-Z and 0-9 of `f`, when they are all on one 4-bit page.
inline bool letters_of(const openrac::Memory& m, const Font& f, kp::SheetLetters& out) {
    int page = -1;

    // Each letter, then each digit.
    for (std::size_t g = 0; g < out.cells.size(); ++g) {
        const auto code = static_cast<std::uint32_t>(g < 26 ? 'A' + g : '0' + (g - 26));
        const GlyphEntry e = glyph_of(m, f, code);

        // Every letter on the first one's page.
        if (page >= 0 && e.page() != page) {
            return false;
        }

        page = e.page();
        out.cells[g] = e.rect();
        out.down[g] = e.down();
    }

    FontPage p;

    // The page must be there, of 4 bits a texel.
    if (!page_of(m, f, page, p) || p.bits != 4) {
        return false;
    }

    out.texels = m.base() + p.texels;
    out.width = p.width;
    out.height = p.height;
    out.palette = m.base() + p.palette;

    return true;
}

// Paints the keys into the game's fonts and puts the game's back, tick by tick.
class KeyIcons {
public:
    // Paints `labels` into the fonts of the table at `table` (all empty: puts the game's icons
    // back). Paints again when the labels change, or the game changed what was painted.
    void update(const openrac::Memory& m, std::uint32_t table, const kp::Labels& labels) {
        const bool want = std::any_of(labels.begin(), labels.end(), [](const std::string& l) {
            return !l.empty();
        });

        // The game changed a painted image since: its glyphs go back to their places.
        if (m_painted && hash(m) != m_hash) {
            put_places(m);
            m_kept.clear();
            m_painted = false;
            m_tried = {};
            kp::drop_pages();
        }

        // Back on the gamepad: the game's icons go back.
        if (!want) {
            restore(m);
            m_tried = {};
            return;
        }

        std::array<Font, 2> fonts;

        // Fonts not loaded yet are no try: the keys are painted once they are there.
        if (!read_font(m, table, 0, fonts[0]) || !read_font(m, table, 1, fonts[1])) {
            return;
        }

        const std::array<std::uint32_t, 2> headers = {fonts[0].header, fonts[1].header};

        // Nothing changed since the last paint, or the last try that failed.
        if (labels == (m_painted ? m_labels : m_tried) && headers == m_headers) {
            return;
        }

        restore(m);
        m_tried = labels;
        m_headers = headers;
        paint(m, fonts, labels);
    }

    // Forgets what it painted (the fonts are gone): nothing is put back.
    void forget() {
        m_kept.clear();
        m_painted = false;
        m_tried = {};
    }

private:
    // An image's bytes as the game had them.
    struct KeptImage {
        std::uint32_t texels = 0;
        std::vector<std::uint8_t> bytes;
    };

    // A painted font: its images' kept bytes, and its icons' glyphs as the game had them and as
    // painted.
    struct Kept {
        std::vector<KeptImage> images;
        std::uint32_t glyphs = 0;
        std::array<GlyphEntry, kp::kCells> icons{};
        std::array<GlyphEntry, kp::kCells> painted{};
    };

    // Paints `labels` into `fonts`; nothing changes when it cannot.
    void paint(
        const openrac::Memory& m, const std::array<Font, 2>& fonts, const kp::Labels& labels
    ) {
        std::vector<kp::SheetFont> sheets(2);
        std::array<int, 2> key_pages{};

        // Both fonts must be laid out as the game's.
        for (std::size_t i = 0; i < fonts.size(); ++i) {
            // A font not laid out so is not painted.
            if (!sheet_of(m, fonts[i], sheets[i], key_pages[i])) {
                return;
            }
        }

        keep(m, fonts, sheets);
        kp::SheetLetters letters;
        // The narrower font's letters fit the keys (the second font's), else the first's.
        const bool have = letters_of(m, fonts[1], letters) || letters_of(m, fonts[0], letters);
        std::vector<kp::Placement> placed;

        // A font with no room for its keys keeps the game's icons.
        if (!kp::paint_sheets(sheets, have ? &letters : nullptr, labels, placed)) {
            m_kept.clear();
            return;
        }

        point_glyphs(m, fonts, key_pages, placed);

        // The icons as they are now: only these are put back.
        for (std::size_t i = 0; i < fonts.size(); ++i) {
            // Each icon's glyph.
            for (std::size_t c = 0; c < kIconGlyphs.size(); ++c) {
                m_kept[i].painted[c] = glyph_of(m, fonts[i], kIconGlyphs[c]);
            }
        }

        m_painted = true;
        m_labels = labels;
        m_hash = hash(m);
    }

    // Keeps each font's images and its icons' glyphs, to put back later.
    void keep(
        const openrac::Memory& m,
        const std::array<Font, 2>& fonts,
        const std::vector<kp::SheetFont>& sheets
    ) {
        m_kept.assign(fonts.size(), {});

        const auto keep_image = [&](const std::uint8_t* texels, int bytes) {
            return KeptImage{
                static_cast<std::uint32_t>(texels - m.base()), {texels, texels + bytes}
            };
        };

        // Each font's kept images and icons.
        for (std::size_t i = 0; i < fonts.size(); ++i) {
            Kept& k = m_kept[i];
            const kp::SheetFont& s = sheets[i];

            k.images.push_back(keep_image(s.texels, s.rows * s.width / 2));
            k.glyphs = fonts[i].glyphs;

            // The other image, once, from the first icon in it.
            for (const kp::OtherCell& o : s.other) {
                // An icon in it.
                if (o.texels != nullptr) {
                    k.images.push_back(keep_image(o.texels, o.width * o.rows));
                    break;
                }
            }

            // Each icon's glyph as the game has it.
            for (std::size_t c = 0; c < kIconGlyphs.size(); ++c) {
                k.icons[c] = glyph_of(m, fonts[i], kIconGlyphs[c]);
            }
        }
    }

    // Points each moved key's glyph at its new cell, drawn from L1's page.
    static void point_glyphs(
        const openrac::Memory& m,
        const std::array<Font, 2>& fonts,
        const std::array<int, 2>& key_pages,
        const std::vector<kp::Placement>& placed
    ) {
        // Each font's moved keys.
        for (std::size_t i = 0; i < fonts.size(); ++i) {
            // Each icon that moved.
            for (std::size_t c = 0; c < kIconGlyphs.size(); ++c) {
                const kp::Placed& p = placed[i][c];

                // A key over the game's own cell keeps its glyph.
                if (!p.moved) {
                    continue;
                }

                const std::uint32_t at = fonts[i].glyphs + kIconGlyphs[c] * 8u;
                const GlyphEntry e = glyph_of(m, fonts[i], kIconGlyphs[c]);

                m.write<std::uint32_t>(
                    at,
                    (e.w0 & ~kPlaceBits0) | static_cast<std::uint32_t>(key_pages[i])
                        | (static_cast<std::uint32_t>(p.at.x) << 16)
                );
                m.write<std::uint32_t>(
                    at + 4u, (e.w4 & ~kPlaceBits4) | static_cast<std::uint32_t>(p.at.y)
                );
            }
        }
    }

    // Puts each kept icon's glyph back where the game had it. A glyph that is not as painted is the
    // game's own again, or its table is gone and the memory another's: it stays as it is.
    void put_places(const openrac::Memory& m) const {
        // Each kept font's icons.
        for (const Kept& k : m_kept) {
            // Each icon's place.
            for (std::size_t c = 0; c < kIconGlyphs.size(); ++c) {
                const std::uint32_t at = k.glyphs + kIconGlyphs[c] * 8u;

                // Only the words this wrote.
                if (m.read<std::uint32_t>(at) == k.painted[c].w0
                    && m.read<std::uint32_t>(at + 4u) == k.painted[c].w4) {
                    m.write<std::uint32_t>(at, k.icons[c].w0);
                    m.write<std::uint32_t>(at + 4u, k.icons[c].w4);
                }
            }
        }
    }

    // Puts the game's images and glyphs back, when painted.
    void restore(const openrac::Memory& m) {
        // Nothing painted: nothing to put back.
        if (!m_painted) {
            return;
        }

        // Each kept font.
        for (const Kept& k : m_kept) {
            // Its images go back.
            for (const KeptImage& image : k.images) {
                std::memcpy(m.base() + image.texels, image.bytes.data(), image.bytes.size());
            }
        }

        put_places(m);
        m_kept.clear();
        m_painted = false;
        kp::drop_pages();
    }

    // FNV-1a of the kept images as they are now.
    [[nodiscard]] std::uint64_t hash(const openrac::Memory& m) const {
        std::uint64_t h = 0xCBF29CE484222325ull;

        // Every kept font.
        for (const Kept& k : m_kept) {
            // Every image's bytes.
            for (const KeptImage& image : k.images) {
                const std::uint8_t* at = m.base() + image.texels;

                // Each byte goes into the hash.
                for (std::size_t i = 0; i < image.bytes.size(); ++i) {
                    h = (h ^ at[i]) * 0x100000001B3ull;
                }
            }
        }

        return h;
    }

    std::vector<Kept> m_kept;                  // the painted fonts' game texels and glyphs
    bool m_painted = false;                    // true while the fonts show keys
    kp::Labels m_labels{};                     // the labels painted
    kp::Labels m_tried{};                      // the labels last tried, painted or not
    std::array<std::uint32_t, 2> m_headers{};  // the fonts last tried, by their headers
    std::uint64_t m_hash = 0;                  // the painted images' hash right after painting
};

}  // namespace kbm3
