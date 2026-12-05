// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

/**
 * Tests of the renderer tests' PS2 model (src/oracle): a list stream as OPENRAC_LIST_STREAM writes
 * it, made here from GIF packets sent with VIF DIRECT, read back and drawn tick by tick. No game
 * data is used.
 */

#include <cstdio>
#include <string>
#include <vector>

#include "check.h"
#include "oracle/calls.h"
#include "oracle/oracle.h"

using namespace ps2;

namespace {

constexpr u32 kOffset = 2048;

/** A tick's VIF data: one DIRECT packet of A+D register writes. */
struct List {
    std::vector<std::pair<u8, u64>> writes;

    void set(u8 reg, u64 value) { writes.emplace_back(reg, value); }

    /** A vertex in pixels (XYZ2, 12.4 fixed point with the offset). */
    void xyz(u32 x, u32 y) {
        set(gsreg::XYZ2, u64{(x + kOffset) * 16} | (u64{(y + kOffset) * 16} << 16));
    }

    std::vector<u8> bytes() const {
        std::vector<u8> out;
        auto word = [&](u32 w) {
            for (int i = 0; i < 4; i++) {
                out.push_back(static_cast<u8>(w >> (8 * i)));
            }
        };
        auto dword = [&](u64 d) {
            word(static_cast<u32>(d));
            word(static_cast<u32>(d >> 32));
        };
        // Three NOPs put the DIRECT code last in its quadword, so its data starts on a quadword.
        const u32 qwc = static_cast<u32>(writes.size()) + 1;
        word(0);
        word(0);
        word(0);
        word(0x50000000u | qwc);
        // GIF tag: NLOOP, EOP, PACKED, one register (A+D).
        dword(u64{writes.size()} | (u64{1} << 15) | (u64{1} << 60));
        dword(0xE);
        for (const auto& [reg, value] : writes) {
            dword(value);
            dword(reg);
        }
        return out;
    }
};

/** The set-up a frame starts with: a 512-wide target at page 0, scissor 512 x 416. */
void target(List& l) {
    l.set(gsreg::PRMODECONT, 1);
    l.set(gsreg::FRAME_1, u64{8} << 16);
    l.set(gsreg::ZBUF_1, 200 | (u64{1} << 32));
    l.set(gsreg::XYOFFSET_1, u64{kOffset * 16} | (u64{kOffset * 16} << 32));
    l.set(gsreg::SCISSOR_1, (u64{511} << 16) | (u64{415} << 48));
    l.set(gsreg::TEST_1, (u64{1} << 16) | (u64{1} << 17));
}

void sprite(List& l, u32 rgba, u32 x0, u32 y0, u32 x1, u32 y1) {
    l.set(gsreg::PRIM, 6);
    l.set(gsreg::RGBAQ, rgba);
    l.xyz(x0, y0);
    l.xyz(x1, y1);
}

/** Writes a stream of the given ticks' lists; returns its path. */
std::string stream(const std::vector<std::vector<u8>>& ticks) {
    const std::string path = "oracle-test.stream";
    std::FILE* f = std::fopen(path.c_str(), "wb");
    std::fwrite("ORLSTRM1", 1, 8, f);
    u32 tick = 100;
    for (const std::vector<u8>& vif : ticks) {
        const u32 head[4] = {0x544C524Fu, tick++, 7, static_cast<u32>(vif.size())};
        std::fwrite(head, 4, 4, f);
        std::fwrite(vif.data(), 1, vif.size(), f);
    }
    std::fclose(f);
    return path;
}

u32 at(const Image& image, int x, int y) {
    return image.pixels[static_cast<std::size_t>(y * image.width + x)] & 0xFFFFFFu;
}

void test_reads_and_draws_ticks() {
    List first;
    target(first);
    sprite(first, 0x000000FF, 10, 20, 30, 40);
    List second;
    sprite(second, 0x0000FF00, 100, 100, 110, 110);
    oracle::StreamReader reader(stream({first.bytes(), second.bytes()}));
    CHECK(reader.ok());

    oracle::Oracle model;
    oracle::Record r;
    CHECK(reader.next(r));
    CHECK_EQ(r.tick, 100u);
    CHECK_EQ(r.level, 7);
    const oracle::Tick one = model.feed(r, true);
    CHECK_EQ(one.primitives, u64{1});
    CHECK(one.main_target() == "frame 0/8 psm 00");
    CHECK_EQ(one.scissor.at(one.main_target()).first, 512);
    CHECK_EQ(one.scissor.at(one.main_target()).second, 416);
    CHECK_EQ(one.drawn.size(), std::size_t{1});
    CHECK_EQ(one.drawn[0].x0, 10);
    CHECK_EQ(one.drawn[0].y1, 40);

    // The second tick keeps the first's registers, as the GS does, but starts from a black
    // buffer, as the port's world under the list does.
    CHECK(reader.next(r));
    const oracle::Tick two = model.feed(r, false);
    CHECK_EQ(two.primitives, u64{1});
    CHECK(two.drawn.empty());
    const Image picture = model.picture(two.main_target(), 512, 416);
    CHECK_EQ(picture.width, 512);
    CHECK_EQ(at(picture, 15, 25), 0u);
    CHECK_EQ(at(picture, 105, 105), 0x00FF00u);
    CHECK_EQ(at(picture, 200, 200), 0u);
    CHECK(!reader.next(r));

    // One state line, seen twice (the colour is not part of the state).
    CHECK_EQ(model.states().size(), std::size_t{1});
    CHECK_EQ(model.states().begin()->second, u64{2});
    CHECK(model.picture("nothing", 4, 4).pixels.empty());
}

void test_keeps_the_picture_when_asked() {
    List first;
    target(first);
    sprite(first, 0x000000FF, 10, 20, 30, 40);
    List second;
    sprite(second, 0x0000FF00, 100, 100, 110, 110);
    oracle::StreamReader reader(stream({first.bytes(), second.bytes()}));
    oracle::Oracle model;
    model.set_clear_each_tick(false);
    oracle::Record r;
    CHECK(reader.next(r));
    model.feed(r, false);
    CHECK(reader.next(r));
    const oracle::Tick two = model.feed(r, false);
    const Image picture = model.picture(two.main_target(), 512, 416);
    CHECK_EQ(at(picture, 15, 25), 0x0000FFu);
    CHECK_EQ(at(picture, 105, 105), 0x00FF00u);
}

void test_leaves_whole_frame_fills_out() {
    // A clear over the whole 416-line scissor, then a small sprite: the clear is the port's own.
    List l;
    target(l);
    sprite(l, 0x0000FF00, 0, 0, 512, 416);
    sprite(l, 0x000000FF, 10, 20, 30, 40);
    oracle::StreamReader reader(stream({l.bytes()}));
    oracle::Record r;
    CHECK(reader.next(r));
    oracle::Oracle model;
    const oracle::Tick t = model.feed(r, false);
    CHECK_EQ(model.fills_left_out(), u64{1});
    const Image left_out = model.picture(t.main_target(), 512, 416);
    CHECK_EQ(at(left_out, 200, 200), 0u);
    CHECK_EQ(at(left_out, 15, 25), 0x0000FFu);

    oracle::StreamReader again(stream({l.bytes()}));
    CHECK(again.next(r));
    oracle::Oracle drawn;
    drawn.set_fills_as_clear(false);
    const oracle::Tick u = drawn.feed(r, false);
    CHECK_EQ(drawn.fills_left_out(), u64{0});
    CHECK_EQ(at(drawn.picture(u.main_target(), 512, 416), 200, 200), 0x00FF00u);
}

void test_frame_copies_do_not_pick_the_target() {
    // The game copies the last picture (page 0) to the other buffer (page 112) over the whole
    // scissor, then draws a small sprite at page 0: the picture is at page 0.
    List l;
    target(l);
    l.set(gsreg::FRAME_1, 112 | (u64{8} << 16));
    l.set(gsreg::TEX0_1, (u64{8} << 14) | (u64{10} << 26) | (u64{10} << 30));
    l.set(gsreg::PRIM, 0x16);
    l.set(gsreg::RGBAQ, 0x80808080);
    l.xyz(0, 0);
    l.xyz(512, 416);
    l.set(gsreg::FRAME_1, u64{8} << 16);
    sprite(l, 0x000000FF, 10, 20, 30, 40);
    oracle::StreamReader reader(stream({l.bytes()}));
    oracle::Record r;
    CHECK(reader.next(r));
    oracle::Oracle model;
    const oracle::Tick t = model.feed(r, false);
    CHECK_EQ(t.primitives, u64{2});
    CHECK(t.main_target() == "frame 0/8 psm 00");
}

void test_off_screen_targets_do_not_pick_the_target() {
    // A wide strip drawn off screen (page 300, 128 lines) covers more area than the picture.
    List l;
    target(l);
    sprite(l, 0x000000FF, 10, 20, 30, 40);
    l.set(gsreg::FRAME_1, 300 | (u64{8} << 16));
    l.set(gsreg::SCISSOR_1, (u64{511} << 16) | (u64{127} << 48));
    sprite(l, 0x0000FF00, 0, 0, 512, 128);
    oracle::StreamReader reader(stream({l.bytes()}));
    oracle::Record r;
    CHECK(reader.next(r));
    oracle::Oracle model;
    const oracle::Tick t = model.feed(r, false);
    CHECK(t.main_target() == "frame 0/8 psm 00");
}

void test_starts_each_tick_at_a_command() {
    // The second tick's list is cut off inside its DIRECT packet, as a list the port could not
    // walk to its end. The third tick still draws its own sprite.
    List setup;
    target(setup);
    List cut_list;
    sprite(cut_list, 0x000000FF, 10, 20, 30, 40);
    std::vector<u8> cut = cut_list.bytes();
    cut.resize(cut.size() - 32);
    List third;
    sprite(third, 0x0000FF00, 100, 100, 110, 110);
    oracle::StreamReader reader(stream({setup.bytes(), cut, third.bytes()}));
    oracle::Oracle model;
    oracle::Record r;
    for (int i = 0; i < 2; i++) {
        CHECK(reader.next(r));
        model.feed(r, false);
    }
    CHECK(reader.next(r));
    const oracle::Tick last = model.feed(r, false);
    CHECK_EQ(last.primitives, u64{1});
    CHECK_EQ(at(model.picture("frame 0/8 psm 00", 512, 416), 105, 105), 0x00FF00u);
}

void push64(std::vector<u8>& out, u64 v) {
    for (int i = 0; i < 8; i++) {
        out.push_back(static_cast<u8>(v >> (8 * i)));
    }
}

void test_applies_uploads() {
    // An "ORLI" record as the port writes it: DIRECT, the transfer registers, IMAGE, 4 x 4 red
    // pixels in 32 bits to page 20.
    std::vector<u8> vif;
    push64(vif, 0);
    push64(vif, u64{0x50000000u | (6 + 4)} << 32);
    push64(vif, 4 | (u64{1} << 60));
    push64(vif, 0xE);
    push64(vif, (u64{640} << 32) | (u64{1} << 48));
    push64(vif, 0x50);
    push64(vif, 0);
    push64(vif, 0x51);
    push64(vif, 4 | (u64{4} << 32));
    push64(vif, 0x52);
    push64(vif, 0);
    push64(vif, 0x53);
    push64(vif, 4 | (u64{1} << 15) | (u64{2} << 58));
    push64(vif, 0);
    for (int i = 0; i < 16; i++) {
        vif.insert(vif.end(), {0xFF, 0, 0, 0x80});
    }
    const std::string path = "oracle-upload.stream";
    std::FILE* f = std::fopen(path.c_str(), "wb");
    std::fwrite("ORLSTRM1", 1, 8, f);
    const u32 head[4] = {0x494C524Fu, 5, 7, static_cast<u32>(vif.size())};
    std::fwrite(head, 4, 4, f);
    std::fwrite(vif.data(), 1, vif.size(), f);
    std::fclose(f);

    oracle::StreamReader reader(path);
    oracle::Record r;
    CHECK(reader.next(r));
    CHECK(r.upload);
    CHECK_EQ(r.tick, 5u);
    oracle::Oracle model;
    model.upload(r);
    const Image picture = model.picture("frame 20/1 psm 00", 4, 4);
    CHECK_EQ(at(picture, 0, 0), 0x0000FFu);
    CHECK_EQ(at(picture, 3, 3), 0x0000FFu);
    CHECK(!reader.next(r));
}

void put32(std::vector<u8>& out, std::size_t at, u32 v) {
    for (int i = 0; i < 4; i++) {
        out[at + i] = static_cast<u8>(v >> (8 * i));
    }
}

void test_runs_game_calls() {
    // A program of one routine at 0x100000: it takes the list pointer at 0x200000, writes a CNT tag
    // with a DIRECT of one quadword holding a0, moves the pointer on and returns.
    const u32 code[] = {
        0x3C090020u,  // lui   t1, 0x20
        0x8D280000u,  // lw    t0, 0(t1)
        0x3C0A1000u,  // lui   t2, 0x1000
        0x354A0001u,  // ori   t2, t2, 1        CNT, 1 quadword
        0xAD0A0000u,  // sw    t2, 0(t0)
        0x3C0B5000u,  // lui   t3, 0x5000
        0x356B0001u,  // ori   t3, t3, 1        DIRECT 1
        0xAD0B000Cu,  // sw    t3, 12(t0)
        0xAD040010u,  // sw    a0, 16(t0)
        0x25080020u,  // addiu t0, t0, 32
        0x03E00008u,  // jr    ra
        0xAD280000u,  // sw    t0, 0(t1)
    };
    std::vector<u8> elf(0x100 + sizeof(code));
    std::memcpy(
        elf.data(),
        "\x7F"
        "ELF",
        4
    );
    put32(elf, 28, 52);  // program headers
    elf[42] = 32;        // their size
    elf[44] = 1;         // and count
    put32(elf, 52, 1);   // PT_LOAD
    put32(elf, 56, 0x100);
    put32(elf, 60, 0x100000);
    put32(elf, 68, sizeof(code));
    std::memcpy(&elf[0x100], code, sizeof(code));
    std::FILE* f = std::fopen("oracle-test.elf", "wb");
    std::fwrite(elf.data(), 1, elf.size(), f);
    std::fclose(f);

    // entry, a0, a1, a2, gp, list pointer, one range (4 bytes at 0x300000).
    std::vector<u8> record(28 + 12);
    const u32 words[] = {0x100000u, 0x1234u, 0, 0, 0, 0x200000u, 1, 0x300000u, 4, 0xAABBCCDDu};
    for (std::size_t i = 0; i < 10; i++) {
        put32(record, i * 4, words[i]);
    }
    oracle::Calls calls("oracle-test.elf");
    CHECK(calls.ok());
    std::vector<u8> vif;
    CHECK(calls.run(record, vif));
    CHECK_EQ(vif.size(), std::size_t{8 + 16});
    CHECK_EQ(vif[7], u8{0x50});
    CHECK_EQ(vif[8], u8{0x34});
    CHECK_EQ(vif[9], u8{0x12});
    CHECK(!oracle::Calls("oracle-test.missing").ok());
    record.resize(20);
    CHECK(!calls.run(record, vif));
}

void test_draws_calls_in_place() {
    // A call's output goes where the game's list held it: drawn before what follows there, or
    // after the whole list when its place is past the end.
    List head, rest, call;
    target(head);
    sprite(rest, 0x000000FF, 10, 10, 20, 20);
    sprite(call, 0x0000FF00, 10, 10, 20, 20);
    std::vector<u8> list = head.bytes();
    const std::vector<u8> tail = rest.bytes();
    list.insert(list.end(), tail.begin(), tail.end());
    oracle::Record r;
    oracle::Oracle inside, after;
    oracle::StreamReader one(stream({list}));
    CHECK(one.next(r));
    const oracle::Tick t = inside.feed(r, false, {{head.bytes().size(), call.bytes()}});
    CHECK_EQ(t.primitives, u64{2});
    CHECK_EQ(at(inside.picture(t.main_target(), 512, 416), 15, 15), 0x0000FFu);
    const oracle::Tick u = after.feed(r, false, {{SIZE_MAX, call.bytes()}});
    CHECK_EQ(at(after.picture(u.main_target(), 512, 416), 15, 15), 0x00FF00u);
}

void test_counts_writes_to_no_register() {
    List l;
    target(l);
    l.set(0x70, 1);  // no GS register lives at 0x70
    oracle::StreamReader reader(stream({l.bytes()}));
    oracle::Record r;
    CHECK(reader.next(r));
    oracle::Oracle model;
    CHECK_EQ(model.feed(r, false).bad_registers, u64{1});
}

void test_rejects_other_files() {
    std::FILE* f = std::fopen("oracle-test.other", "wb");
    std::fwrite("ORVIF1\0\0", 1, 8, f);
    std::fclose(f);
    CHECK(!oracle::StreamReader("oracle-test.other").ok());
    CHECK(!oracle::StreamReader("oracle-test.missing").ok());
}

void test_writes_ppm() {
    Image image;
    image.width = 2;
    image.height = 1;
    image.pixels = {0xFF0000FFu, 0xFF00FF00u};
    CHECK(oracle::write_ppm("oracle-test.ppm", image));
    std::FILE* f = std::fopen("oracle-test.ppm", "rb");
    char text[64] = {};
    const std::size_t n = std::fread(text, 1, sizeof(text), f);
    std::fclose(f);
    CHECK_EQ(n, std::size_t{11 + 6});
    CHECK(std::string(text, 11) == "P6\n2 1\n255\n");
    CHECK_EQ(static_cast<u8>(text[11]), u8{0xFF});
    CHECK_EQ(static_cast<u8>(text[15]), u8{0xFF});
}

}  // namespace

int main() {
    const TestCase tests[] = {
        {"reads and draws ticks", test_reads_and_draws_ticks},
        {"keeps the picture when asked", test_keeps_the_picture_when_asked},
        {"leaves whole-frame fills out", test_leaves_whole_frame_fills_out},
        {"frame copies do not pick the target", test_frame_copies_do_not_pick_the_target},
        {"off-screen targets do not pick the target",
         test_off_screen_targets_do_not_pick_the_target},
        {"starts each tick at a command", test_starts_each_tick_at_a_command},
        {"applies uploads", test_applies_uploads},
        {"counts writes to no register", test_counts_writes_to_no_register},
        {"runs game calls", test_runs_game_calls},
        {"draws calls in place", test_draws_calls_in_place},
        {"rejects other files", test_rejects_other_files},
        {"writes ppm", test_writes_ppm},
    };
    return run_tests(tests);
}
