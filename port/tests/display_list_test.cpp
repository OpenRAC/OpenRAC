// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The display lists of one picture (game/common/frontend/display_list.h) from invented DMA chains:
// a list copied as it was sent keeps its tags when the game clears its buffer or builds another
// list there before the picture is drawn, as Up Your Arsenal's split screen does.

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

#include "game/common/frontend/display_list.h"
#include "openrac/guest.h"
#include "polaris/core/frame/frame_record.h"
#include "tests/check.h"

// The scratchpad's base, which no chain here reads.
std::uint8_t* openrac_guest_base = nullptr;

namespace {

using openrac::frontend::capture_display_list;
using openrac::frontend::TickDisplayList;
using openrac::renderer::kDropped;

// The two list buffers of the invented memory.
constexpr std::uint32_t kA = 0x100, kB = 0x800;
// Bytes from one tag of a list to the next: the tag and one quadword of data.
constexpr std::uint32_t kStep = 0x20;

// Writes a list of `tags` tags at `root`: CNT tags of one quadword each, then an END.
void build(std::vector<std::uint8_t>& ram, std::uint32_t root, std::uint32_t tags) {
    // Each tag's first word: CNT with a quadword, or END at the last.
    for (std::uint32_t n = 0; n < tags; ++n) {
        const std::uint32_t word = n + 1 < tags ? 0x10000001u : 0x70000000u;

        std::memcpy(&ram[root + n * kStep], &word, sizeof word);
    }
}

// Records a World at each of `anchors`, in order.
openrac::renderer::FrameRecording recording(std::span<const std::uint32_t> anchors) {
    openrac::renderer::FrameRecording r;

    // Each player's view draws its world at a place of its list.
    for (const std::uint32_t anchor : anchors) {
        openrac::renderer::FrameCommand c;

        c.op = openrac::renderer::FrameOp::World;
        c.anchor = anchor;
        r.commands.push_back(c);
    }

    return r;
}

// Two players: the first view's buffer is cleared, for the list after the picture, before the
// picture is drawn. Every command still finds its tag.
void test_a_sent_list_outlives_its_buffer() {
    std::vector<std::uint8_t> ram(0x1000);

    build(ram, kA, 4);
    TickDisplayList sent = capture_display_list(ram, kA, {});

    build(ram, kB, 3);
    std::fill(ram.begin() + kA, ram.begin() + kA + 4 * kStep, std::uint8_t{0});
    const TickDisplayList picture = capture_display_list(ram, kB, std::move(sent));
    const std::uint32_t anchors[]{kA + kStep, kA + 3 * kStep, kB, kB + 2 * kStep};
    const auto places =
        openrac::renderer::place_commands(recording(anchors), picture.tag_addresses);

    CHECK(picture.root == kB);
    CHECK((places == std::vector<std::size_t>{1, 3, 4, 6}));
    CHECK(picture.tag_offsets.size() == 7);
    CHECK(std::ranges::is_sorted(picture.tag_offsets));
}

// Three players: the third view is built over the first one's buffer. Each view's commands go to
// its own list, though the first and the third share their addresses.
void test_two_views_in_one_buffer() {
    std::vector<std::uint8_t> ram(0x1000);

    build(ram, kA, 3);
    TickDisplayList sent = capture_display_list(ram, kA, {});

    build(ram, kB, 3);
    sent = capture_display_list(ram, kB, std::move(sent));
    std::fill(ram.begin() + kA, ram.begin() + kA + 3 * kStep, std::uint8_t{0});
    build(ram, kA, 2);
    const TickDisplayList picture = capture_display_list(ram, kA, std::move(sent));
    const std::uint32_t anchors[]{kA + 2 * kStep, kB + kStep, kA + kStep};
    const auto places =
        openrac::renderer::place_commands(recording(anchors), picture.tag_addresses);

    CHECK((places == std::vector<std::size_t>{2, 4, 7}));
    CHECK(std::ranges::find(places, kDropped) == places.end());
}

}  // namespace

// Runs the tests in order.
int main() {
    test_a_sent_list_outlives_its_buffer();
    test_two_views_in_one_buffer();

    return openrac::test::result();
}
