// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "oracle/oracle.h"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace oracle {

namespace {

// Lines a buffer's scissor reaches when it holds a picture (or its Z): rac1 and rac2 pictures
// are 416 to 448 lines (measured). Smaller ones are drawn off screen (the vendor's icon strip).
constexpr u32 kPictureLines = 400;

u32 u32_at(const u8* p) {
    return u32{p[0]} | (u32{p[1]} << 8) | (u32{p[2]} << 16) | (u32{p[3]} << 24);
}

// A whole-frame fill as the port's direct renderer leaves it out (its frame clear stands in): an
// untextured sprite to the frame, as tall as a scissor of at least 400 lines, that replaces what
// is there (no blending, or (Cs - Cd) * FIX + Cd with FIX at full strength).
bool is_frame_fill(const std::string& state, int y0, int y1) {
    int sx0 = 0, sx1 = 0, sy0 = 0, sy1 = 0;
    unsigned a = 0, b = 0, c = 0, d = 0, fix = 0;
    const auto sc = state.find("scissor ");
    if (state.rfind("prim 6", 0) != 0 || state.find("no texture") == std::string::npos
        || sc == std::string::npos
        || std::sscanf(state.c_str() + sc, "scissor %d-%d,%d-%d", &sx0, &sx1, &sy0, &sy1) != 4) {
        return false;
    }
    const int lines = sy1 - sy0;
    if (lines < 400 || y1 - y0 + 2 < lines) {
        return false;
    }
    const auto blend = state.find(" blend");
    if (blend == std::string::npos || blend > state.find('|')) {
        return true;
    }
    const auto al = state.find("alpha ");
    return al != std::string::npos
           && std::sscanf(state.c_str() + al, "alpha %1u%1u%1u%1u fix %x", &a, &b, &c, &d, &fix)
                  == 5
           && a == 0 && b == 1 && c == 2 && d == 1 && fix >= 0x80;
}

// A strip of a whole-frame copy: a textured sprite as tall as a scissor of at least 400 lines that
// reads the pages of another frame (its texture block a page start, not its own frame's). The game
// copies the last picture to the shown buffer this way before it draws the next one, so with the
// world left out such copies can cover more area than the picture itself.
bool is_frame_copy(const std::string& state, int y0, int y1) {
    constexpr unsigned kBlocksPerPage = 32;  // (documented) GS page = 32 blocks of 256 bytes
    unsigned page = 0, width = 0, block = 0;
    int sx0 = 0, sx1 = 0, sy0 = 0, sy1 = 0;
    const auto frame = state.find("frame ");
    const auto tex = state.find("| tex ");
    const auto sc = state.find("scissor ");
    if (state.rfind("prim 6", 0) != 0 || frame == std::string::npos || tex == std::string::npos
        || sc == std::string::npos
        || std::sscanf(state.c_str() + frame, "frame %u/%u", &page, &width) != 2
        || std::sscanf(state.c_str() + tex, "| tex %u/", &block) != 1
        || std::sscanf(state.c_str() + sc, "scissor %d-%d,%d-%d", &sx0, &sx1, &sy0, &sy1) != 4) {
        return false;
    }
    const int lines = sy1 - sy0;
    return lines >= 400 && y1 - y0 + 2 >= lines && block % kBlocksPerPage == 0
           && block / kBlocksPerPage != page;
}

}  // namespace

StreamReader::StreamReader(const std::string& path) {
    file_ = std::fopen(path.c_str(), "rb");
    char magic[8] = {};
    if (file_ != nullptr
        && (std::fread(magic, 1, 8, file_) != 8 || std::memcmp(magic, "ORLSTRM1", 8) != 0)) {
        std::fclose(file_);
        file_ = nullptr;
    }
}

StreamReader::~StreamReader() {
    if (file_ != nullptr) {
        std::fclose(file_);
    }
}

bool StreamReader::next(Record& out) {
    u8 head[16];
    if (file_ == nullptr || std::fread(head, 1, 16, file_) != 16
        || (std::memcmp(head, "ORLT", 4) != 0 && std::memcmp(head, "ORLI", 4) != 0
            && std::memcmp(head, "ORLQ", 4) != 0 && std::memcmp(head, "ORLM", 4) != 0
            && std::memcmp(head, "ORLP", 4) != 0)) {
        return false;
    }
    out.upload = head[3] == 'I';
    out.call = head[3] == 'Q';
    out.memory = head[3] == 'M';
    out.places = head[3] == 'P';
    out.tick = u32_at(head + 4);
    out.level = static_cast<s32>(u32_at(head + 8));
    out.vif.resize(u32_at(head + 12));
    return std::fread(out.vif.data(), 1, out.vif.size(), file_) == out.vif.size();
}

std::string Tick::main_target() const {
    // A target as tall as a picture first: a smaller one is drawn off screen (the vendor's icon
    // strip). Then any target, when no such one was drawn to.
    for (const bool tall_only : {true, false}) {
        std::string best;
        u64 most = 0;
        for (const auto& [target, pixels] : area) {
            const auto it = scissor.find(target);
            const bool tall =
                it != scissor.end() && it->second.second >= static_cast<int>(kPictureLines);

            // The target with the most area among those allowed in this pass.
            if (pixels > most && (tall || !tall_only)) {
                most = pixels;
                best = target;
            }
        }
        if (!best.empty()) {
            return best;
        }
    }
    return {};
}

Oracle::Oracle(unsigned threads) : graphics_(std::make_unique<ps2::Graphics>()) {
    graphics_->gs.set_threads(threads);
    // Scissor area by state, per tick, to pick the main target's scissor.
    graphics_->gs.on_primitive =
        [this](const std::string& state, int x0, int y0, int x1, int y1, float, float) {
            states_[state]++;
            if (!only_.empty() && state.find(only_) == std::string::npos) {
                graphics_->gs.drop_primitive = true;
                return;
            }
            if (fills_as_clear_ && is_frame_fill(state, y0, y1)) {
                graphics_->gs.drop_primitive = true;
                fills_left_out_++;
                return;
            }
            if (current_ == nullptr) {
                return;
            }
            Tick& t = *current_;
            t.primitives++;
            const auto at = state.find("frame ");
            const auto end = state.find(" mask", at);
            const std::string target =
                at == std::string::npos ? std::string("?") : state.substr(at, end - at);
            const u64 w = x1 >= x0 ? static_cast<u64>(x1 - x0 + 1) : 1;
            const u64 h = y1 >= y0 ? static_cast<u64>(y1 - y0 + 1) : 1;
            // A frame copy is drawn but does not count: it is not where the picture is drawn.
            if (!is_frame_copy(state, y0, y1)) {
                t.area[target] += w * h;
            }
            // "scissor X0-X1,Y0-Y1": the largest seen on the target.
            int sx0 = 0, sx1 = 0, sy0 = 0, sy1 = 0;
            const auto sc = state.find("scissor ");
            if (sc != std::string::npos
                && std::sscanf(state.c_str() + sc, "scissor %d-%d,%d-%d", &sx0, &sx1, &sy0, &sy1)
                       == 4) {
                auto& s = t.scissor[target];
                s.first = std::max(s.first, sx1 + 1);
                s.second = std::max(s.second, sy1 + 1);
            }
            if (keep_) {
                t.drawn.push_back(Primitive{state, x0, y0, x1, y1, graphics_->gs.vertices});
            }
            note_buffers(state);
        };
}

// "frame P/W psm F", "z P psm F" (without "nowrite") and "scissor X0-X1,Y0-Y1" of a state line.
void Oracle::note_buffers(const std::string& state) {
    unsigned page = 0, fbw = 0, psm = 0, zpage = 0, zpsm = 0;
    int sx0 = 0, sx1 = 0, sy0 = 0, sy1 = 0;
    const auto f = state.find("frame ");
    const auto sc = state.find("scissor ");
    if (f == std::string::npos || sc == std::string::npos
        || std::sscanf(state.c_str() + f, "frame %u/%u psm %x", &page, &fbw, &psm) != 3
        || std::sscanf(state.c_str() + sc, "scissor %d-%d,%d-%d", &sx0, &sx1, &sy0, &sy1) != 4
        || fbw == 0 || sx1 < 0 || sy1 < 0) {
        return;
    }
    const auto grow = [&](const std::string& key, u32 bp, u32 fmt) {
        Buffer& b = buffers_[key];
        b.bp = bp;
        b.bw = fbw;
        b.psm = fmt;
        b.width = std::max(b.width, static_cast<u32>(sx1 + 1));
        b.height = std::max(b.height, static_cast<u32>(sy1 + 1));
    };
    grow(state.substr(f, state.find(" mask", f) - f), page * 32, psm);
    const auto z = state.find("| z ");
    if (z != std::string::npos
        && std::sscanf(state.c_str() + z, "| z %u psm %x", &zpage, &zpsm) == 2
        && state.find("nowrite", z) > state.find('|', z + 2)) {
        grow("z " + std::to_string(zpage) + "/" + std::to_string(fbw), zpage * 32, zpsm);
    }
}

void Oracle::clear_buffers() {
    graphics_->gs.finish();
    for (const auto& [key, b] : buffers_) {
        // An off-screen buffer keeps what earlier ticks drew there, as the GS does: the game
        // draws some of them only when they change.
        if (b.height < kPictureLines) {
            continue;
        }
        for (u32 y = 0; y < b.height; y++) {
            for (u32 x = 0; x < b.width; x++) {
                graphics_->gs.memory.write(b.psm, b.bp, b.bw, x, y, 0);
            }
        }
    }
}

Tick Oracle::feed(const Record& record, bool keep_primitives, const std::vector<Insert>& inserts) {
    Tick t;
    t.tick = record.tick;
    t.level = record.level;
    t.bytes = record.vif.size();
    current_ = &t;
    keep_ = keep_primitives;
    graphics_->gs.report_vertices = keep_primitives;
    const auto started = std::chrono::steady_clock::now();
    if (clear_) {
        clear_buffers();
    }
    // A list the port cut short (a tag it could not reach) leaves a command or a GIF packet
    // half read: each tick starts at a command and a GIF tag, as the game's whole lists do.
    graphics_->gs.finish();
    graphics_->vif.drop_partial();
    graphics_->gif.reset();
    const u64 unloaded = graphics_->vif.unloaded_starts;
    const u64 unknown = graphics_->vif.unknown_codes;
    const u64 bad = graphics_->gs.stats.bad_registers;
    // Inside the list, at a tag: the list's own commands are whole there.
    std::size_t done = 0;
    for (const Insert& insert : inserts) {
        if (insert.at < done || insert.at > record.vif.size()) {
            continue;
        }
        graphics_->vif.write(record.vif.data() + done, insert.at - done);
        done = insert.at;
        graphics_->vif.write(insert.vif.data(), insert.vif.size());
    }
    graphics_->vif.write(record.vif.data() + done, record.vif.size() - done);
    for (const Insert& insert : inserts) {
        if (insert.at > record.vif.size()) {
            graphics_->gs.finish();
            graphics_->vif.drop_partial();
            graphics_->gif.reset();
            graphics_->vif.write(insert.vif.data(), insert.vif.size());
        }
    }
    graphics_->gs.finish();
    t.unloaded_starts = graphics_->vif.unloaded_starts - unloaded;
    t.unknown_codes = graphics_->vif.unknown_codes - unknown;
    t.bad_registers = graphics_->gs.stats.bad_registers - bad;
    t.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started)
               .count();
    current_ = nullptr;
    return t;
}

void Oracle::upload(const Record& record) {
    graphics_->gs.finish();
    graphics_->vif.drop_partial();
    graphics_->gif.reset();
    graphics_->vif.write(record.vif.data(), record.vif.size());
    graphics_->gs.finish();
}

ps2::Image Oracle::picture(const std::string& target, int width, int height) {
    unsigned page = 0, fbw = 0, psm = 0;
    if (std::sscanf(target.c_str(), "frame %u/%u psm %x", &page, &fbw, &psm) != 3 || fbw == 0) {
        return {};
    }
    graphics_->gs.finish();
    return graphics_->gs.snapshot(page * 32, fbw, psm, width, height);
}

bool write_ppm(const std::string& path, const ps2::Image& image) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (f == nullptr) {
        return false;
    }
    std::fprintf(f, "P6\n%d %d\n255\n", image.width, image.height);
    std::vector<u8> row(static_cast<std::size_t>(image.width) * 3);
    for (int y = 0; y < image.height; y++) {
        for (int x = 0; x < image.width; x++) {
            const u32 p = image.pixels[static_cast<std::size_t>(y * image.width + x)];
            row[static_cast<std::size_t>(x) * 3 + 0] = static_cast<u8>(p);
            row[static_cast<std::size_t>(x) * 3 + 1] = static_cast<u8>(p >> 8);
            row[static_cast<std::size_t>(x) * 3 + 2] = static_cast<u8>(p >> 16);
        }
        std::fwrite(row.data(), 1, row.size(), f);
    }
    return std::fclose(f) == 0;
}

}  // namespace oracle
