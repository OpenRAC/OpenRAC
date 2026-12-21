// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// rac3's list-build edge (game/rac3-pal/host/frame_list_owner.h) through synthetic reset and swap
// operations and the actual CPU FrameRecorder matching used by the frontend: the recording of a
// buffer the game rebuilds is retired at its reset or swap, so a fill recorded for the buffer's
// last frame does not wait for an anchor the new list never reaches. Invented cursor and tag
// addresses; no game bytes, packet headers or textures.

#include <array>
#include <cstdint>

#include "frame_list_owner.h"
#include "openrac/frame.h"
#include "renderer/frame/frame_record.h"
#include "tests/check.h"

namespace {

// Invented RAM addresses; only the fixture's cursor word is dereferenced, never a destination list.
constexpr gaddr kCursorWord = 0x10;
constexpr gaddr kA = 0x16000;
constexpr gaddr kB = 0x17000;
constexpr gaddr kFill = kA + 0x90;

struct Fixture;
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): C callbacks get no context
Fixture* g_fixture = nullptr;

// Owns the invented cursor word and the recorder without a game program.
struct Fixture {
    std::array<std::uint32_t, 16> words{};      // Readable synthetic cursor storage.
    openrac::renderer::FrameRecorder recorder;  // The actual recording/ownership implementation.
    gaddr next = kA;                            // Root the next original operation selects.
    int calls = 0;                              // Delegated operations run.

    // Installs the fixture for the synchronous wrapper and the native recorder callback.
    Fixture() {
        CHECK(g_fixture == nullptr);
        g_fixture = this;
        openrac_guest_base = reinterpret_cast<std::uint8_t*>(words.data());
        openrac_guest_ram_size = GUEST_RAM_SIZE;
    }

    // Revokes the borrowed storage and callback state before their owner is destroyed.
    ~Fixture() {
        openrac_guest_base = nullptr;
        g_fixture = nullptr;
    }

    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;
    Fixture(Fixture&&) = delete;
    Fixture& operator=(Fixture&&) = delete;

    // Records a fill at the invented reached cursor and closes the recording.
    void record_fill() {
        recorder.open();
        recorder.set_anchor(kFill);
        openrac::renderer::FrameCommand command;

        command.op = openrac::renderer::FrameOp::Fill;
        recorder.push(command);
        recorder.close();
    }
};

// A synthetic reset or swap: it selects the buffer the fixture names, as the game's does.
void synthetic_rebuild() {
    ++g_fixture->calls;
    g_fixture->words[kCursorWord / sizeof(std::uint32_t)] = g_fixture->next;
}

// The root read after, not before, the game's own operation ran once.
void test_helper_runs_the_operation_once_and_announces_its_root() {
    Fixture fixture;

    rac3_frame_list_rebuilt(synthetic_rebuild, kCursorWord);
    CHECK(fixture.calls == 1);
    CHECK(fixture.recorder.open().list_root == kA);
}

// A fill recorded for a buffer is retired when the game rebuilds that buffer, even though the new
// build records nothing: it is not a late list's command waiting for a tag.
void test_a_rebuilt_buffers_old_fill_is_retired() {
    Fixture fixture;
    const std::uint32_t tags[]{kA, kFill};

    rac3_frame_list_rebuilt(synthetic_rebuild, kCursorWord);
    fixture.record_fill();
    CHECK(fixture.recorder.match(kA, tags) != nullptr);
    rac3_frame_list_rebuilt(synthetic_rebuild, kCursorWord);
    fixture.recorder.close();
    CHECK(fixture.calls == 2);
    CHECK(fixture.recorder.match(kA, tags) == nullptr);
    CHECK(fixture.recorder.latest_unanchored() == nullptr);
}

// The other buffer's recording survives the swap to a new one: a late list still matches it.
void test_swap_keeps_the_submitted_buffer() {
    Fixture fixture;
    const std::uint32_t tags[]{kA, kFill};

    rac3_frame_list_rebuilt(synthetic_rebuild, kCursorWord);
    fixture.record_fill();
    fixture.next = kB;
    rac3_frame_list_rebuilt(synthetic_rebuild, kCursorWord);
    fixture.recorder.close();
    CHECK(fixture.recorder.open().list_root == kB);
    CHECK(fixture.recorder.match(kA, tags) != nullptr);
}

}  // namespace

extern "C" {

std::uint8_t* openrac_guest_base = nullptr;
std::uint32_t openrac_guest_ram_size = GUEST_RAM_SIZE;

// Captures the C API as game_host.cpp does: normalized ownership enters the real recorder.
void openrac_frame_list_begin(gaddr root) {
    g_fixture->recorder.begin_list(openrac_frame_ram_cursor(root));
}

}  // extern "C"

int main() {
    test_helper_runs_the_operation_once_and_announces_its_root();
    test_a_rebuilt_buffers_old_fill_is_retired();
    test_swap_keeps_the_submitted_buffer();
    return openrac::test::result();
}
