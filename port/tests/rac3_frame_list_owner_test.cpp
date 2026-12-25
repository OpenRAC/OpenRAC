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
#include "polaris/core/frame/frame_record.h"
#include "standalone_recording.h"
#include "tests/check.h"

namespace {

// Invented RAM addresses; only the fixture's cursor word is dereferenced, never a destination list.
constexpr gaddr kCursorWord = 0x10;
constexpr gaddr kA = 0x16000;
constexpr gaddr kB = 0x17000;
constexpr gaddr kFill = kA + 0x90;

// The list whose settings are followed, and whether it was told of as the other of the two.
gaddr g_followed = 0;
int g_swapped = 0;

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

    rac3_frame_list_rebuilt(synthetic_rebuild, kCursorWord, 1);
    CHECK(fixture.calls == 1);
    CHECK(fixture.recorder.open().list_root == kA);
    CHECK(g_followed == kA && g_swapped == 1);
}

// A fill recorded for a buffer is retired when the game rebuilds that buffer, even though the new
// build records nothing: it is not a late list's command waiting for a tag.
void test_a_rebuilt_buffers_old_fill_is_retired() {
    Fixture fixture;
    const std::uint32_t tags[]{kA, kFill};

    rac3_frame_list_rebuilt(synthetic_rebuild, kCursorWord, 1);
    fixture.record_fill();
    CHECK(fixture.recorder.match(kA, tags) != nullptr);
    rac3_frame_list_rebuilt(synthetic_rebuild, kCursorWord, 1);
    fixture.recorder.close();
    CHECK(fixture.calls == 2);
    CHECK(fixture.recorder.match(kA, tags) == nullptr);
    CHECK(openrac::test::standalone_recording(fixture.recorder) == nullptr);
}

// The other buffer's recording survives the swap to a new one: a late list still matches it.
void test_swap_keeps_the_submitted_buffer() {
    Fixture fixture;
    const std::uint32_t tags[]{kA, kFill};

    rac3_frame_list_rebuilt(synthetic_rebuild, kCursorWord, 1);
    fixture.record_fill();
    fixture.next = kB;
    rac3_frame_list_rebuilt(synthetic_rebuild, kCursorWord, 1);
    fixture.recorder.close();
    CHECK(fixture.recorder.open().list_root == kB);
    CHECK(fixture.recorder.match(kA, tags) != nullptr);
}

// Records one command of player `view`'s view, anchored to `list`, between the view's edges.
void record_view(Fixture& fixture, std::uint32_t view, gaddr list) {
    fixture.recorder.set_anchor(list);
    fixture.recorder.view_begin(view, {0.0f, 0.0f, 512.0f, 224.0f});
    openrac::renderer::FrameCommand command;

    command.op = openrac::renderer::FrameOp::World;
    command.index = 1;
    fixture.recorder.push(command);
    fixture.recorder.view_end();
}

// Runs a split-screen picture of `views` views as the maps' loop does, from the header list's
// buffer `header`, and returns the buffer its last list is in.
gaddr split_picture(Fixture& fixture, rac3_map_lists& lists, int views, gaddr header) {
    gaddr list = header;

    // Each view swaps to the other buffer first.
    for (int view = 0; view < views; ++view) {
        list = list == kA ? kB : kA;
        fixture.next = list;
        rac3_map_list_rebuilt(&lists, synthetic_rebuild, kCursorWord, 1);
        rac3_map_views_begin(&lists, views);
        record_view(fixture, static_cast<std::uint32_t>(view), list);
    }

    rac3_map_views_end(&lists);
    fixture.recorder.close();

    return list;
}

// Every player's view is in the recording the picture's last list draws with, for two, three and
// four players, and in the picture after it too, whose header list starts in the other buffer.
void test_a_split_picture_is_one_recording() {
    // Two, three and four players.
    for (int views = 2; views <= 4; ++views) {
        Fixture fixture;
        rac3_map_lists lists{};
        const std::uint32_t tags[]{kB, kA};
        gaddr header = kA;

        fixture.next = header;
        rac3_map_list_rebuilt(&lists, synthetic_rebuild, kCursorWord, 1);

        // Two pictures in a row.
        for (int picture = 0; picture < 2; ++picture) {
            const gaddr last = split_picture(fixture, lists, views, header);
            const auto* recording = fixture.recorder.match(last, tags);

            CHECK(recording != nullptr);

            // Do not read a recording that was not found.
            if (recording != nullptr) {
                CHECK(recording->views.size() == static_cast<std::size_t>(views));
            }

            header = last == kA ? kB : kA;
            fixture.next = header;
            rac3_map_list_rebuilt(&lists, synthetic_rebuild, kCursorWord, 1);
            CHECK(fixture.recorder.open().list_root == header);
        }
    }
}

// One screen's maps announce each swap, as every other program of the game does.
void test_one_screen_announces_every_swap() {
    Fixture fixture;
    rac3_map_lists lists{};

    rac3_map_list_rebuilt(&lists, synthetic_rebuild, kCursorWord, 1);
    CHECK(fixture.recorder.open().list_root == kA);
    fixture.next = kB;
    rac3_map_list_rebuilt(&lists, synthetic_rebuild, kCursorWord, 1);
    CHECK(fixture.recorder.open().list_root == kB);
    CHECK(fixture.calls == 2);
}

}  // namespace

// Notes the list whose settings are followed from now on.
extern "C" void openrac_ui_state_list(gaddr from, int swapped) {
    g_followed = from;
    g_swapped = swapped;
}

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
    test_a_split_picture_is_one_recording();
    test_one_screen_announces_every_swap();
    return openrac::test::result();
}
