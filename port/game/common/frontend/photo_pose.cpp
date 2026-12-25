// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's poses (photo_pose.h): the hero's sequences read from his class in game memory, a
// frame of one evaluated to joint matrices, and the blend between poses. Game thread only, but for
// hero_pose_count.

#include "game/common/frontend/photo_pose.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <span>
#include <vector>

#include "openrac/memory.h"
#include "polaris/features/scene/moby_pose.h"

namespace openrac::frontend {
namespace {

// One joint's matrix, as the kept scene holds it.
using Columns = scene::LevelScene::JointColumns;

constexpr float kBlendSeconds = 0.35f;  // a change of pose

// The address bits of a pointer in game memory; the top three pick a view of it (assumed).
constexpr std::uint32_t kAddress = 0x1FFFFFFFu;

// The pose drawn last, the game's own under it, and the blend between two.
struct PoseState {
    std::uint64_t frame = ~0ull;   // the kept tick `game` was read from
    std::uint32_t hero = 0;        // the hero's address then
    std::vector<Columns> game;     // the game's own pose of that tick
    std::vector<Columns> from;     // the pose a blend starts from
    std::vector<Columns> drawn;    // the pose drawn last
    std::optional<PoseChoice> to;  // the pose a blend goes to (none: the game's)
    float t = 1.0f;                // 0 to 1: the blend, done at 1
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): pose_hero and hero_pose_count are free functions that carry no state pointer (11.4)

// The pose drawn last and its blend. Game thread only.
PoseState g_pose;

// Atomic; written by pose_hero, read from any thread.
std::atomic<int> g_count{0};  // hero_pose_count

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// The game's memory as bytes, its addresses as offsets.
std::span<const std::uint8_t> ram() {
    const runtime::Memory& m = runtime::Memory::get();

    return {m.base(), m.ram_size()};
}

// The `T` at `at` in `bytes`, or a zero `T` when it is not all inside.
template <typename T>
T read(std::span<const std::uint8_t> bytes, std::uint32_t at) {
    T v{};

    // Inside memory only.
    if (at + sizeof(T) <= bytes.size()) {
        std::memcpy(&v, bytes.data() + at, sizeof(T));
    }

    return v;
}

// The hero in `kept`: its place in `live`, or none.
std::optional<std::size_t> hero_of(const Kept& kept) {
    // Each live moby; the hero is his shadow's anchor with a pose.
    for (std::size_t i = 0; i < kept.live.size() && i < kept.joints.size(); ++i) {
        // Posed, and the hero.
        if (kept.live[i].hero_shadow_anchor && kept.live[i].palette >= 0 && kept.joints[i] > 0) {
            return i;
        }
    }

    return std::nullopt;
}

// The hero's class's sequence `sequence`: its address and its frame count.
std::optional<std::pair<std::uint32_t, int>> sequence_of(std::uint32_t hero, int sequence) {
    const auto bytes = ram();
    // The class is at moby +0x24 (seen in game code: MobyAnimEval, polaris/features/scene/moby_pose.h); its sequence
    // count is the byte at +0x0C, its sequence table at +0x48 (assumed).
    const std::uint32_t cls = read<std::uint32_t>(bytes, hero + 0x24) & kAddress;

    // No class, or past its sequences.
    if (cls == 0 || sequence < 0 || sequence >= read<std::uint8_t>(bytes, cls + 0x0C)) {
        return std::nullopt;
    }

    const std::uint32_t entry =
        read<std::uint32_t>(bytes, cls + 0x48 + 4u * static_cast<std::uint32_t>(sequence))
        & kAddress;
    const int count = read<std::uint8_t>(bytes, entry + 0x10);  // frame count (assumed)

    // An empty sequence.
    if (entry == 0 || count < 1) {
        return std::nullopt;
    }

    return std::pair{entry, count};
}

// `choice`'s pose of the hero, as palette columns; empty when it cannot be read.
std::vector<Columns> posed(std::uint32_t hero, const PoseChoice& choice) {
    const auto seq = sequence_of(hero, choice.sequence);

    // Not a sequence of his.
    if (!seq) {
        return {};
    }

    const auto bytes = ram();

    const auto [sequence, count] = *seq;
    const float at = std::clamp(choice.frame, 0.0f, 1.0f) * static_cast<float>(count - 1);
    const int i = std::min(static_cast<int>(at), count - 1);
    const int next = std::min(i + 1, count - 1);

    // The class's joint count, the byte at +0x08 (seen in game code: MobyAnimEval).
    const std::size_t joints =
        read<std::uint8_t>(bytes, (read<std::uint32_t>(bytes, hero + 0x24) & kAddress) + 0x08);
    scene::AnimKeys keys;

    // The two frames as bytes: Going Commando's are unpacked first.
    keys.a_frame = scene::sequence_frame(bytes, sequence, i, joints);
    keys.b_frame = scene::sequence_frame(bytes, sequence, next, joints);
    keys.t = at - static_cast<float>(i);

    // A frame that cannot be read.
    if (keys.a_frame.empty() || keys.b_frame.empty()) {
        return {};
    }

    const auto pose = scene::moby_palette(bytes, hero, keys);
    std::vector<Columns> out;

    out.reserve(pose.size());

    // Each joint, as frame.cpp lays it out (columns; translation in mesh units).
    for (const auto& f : pose) {
        Columns c{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

        // Its three axes.
        for (int k = 0; k < 3; ++k) {
            c[4 * k + 0] = f[k][0];
            c[4 * k + 1] = f[k][1];
            c[4 * k + 2] = f[k][2];
            c[4 * k + 3] = 0.0f;
        }

        // The translation, 1024 to a mesh unit (assumed).
        c[12] = f[3][0] / 1024.0f;
        c[13] = f[3][1] / 1024.0f;
        c[14] = f[3][2] / 1024.0f;
        out.push_back(c);
    }

    return out;
}

// The hero's sequence count, or 0 when his first frame cannot be read (a game that lays its
// frames out otherwise). Checked once per class.
int readable_poses(std::uint32_t hero, std::uint32_t cls) {
    static std::uint32_t checked = 0;
    static int count = 0;

    // Known already.
    if (cls == checked) {
        return count;
    }

    checked = cls;
    count = 0;
    // No class has no sequences.
    const auto seq = cls == 0 ? std::nullopt : sequence_of(hero, 0);

    // No first sequence.
    if (!seq) {
        return count;
    }

    const auto bytes = ram();

    // A frame the evaluator reads.
    if (!scene::sequence_frame(bytes, seq->first, 0, read<std::uint8_t>(bytes, cls + 0x08))
             .empty()) {
        count = read<std::uint8_t>(bytes, cls + 0x0C);
    }

    return count;
}

// Whether `a` and `b` ask for the same pose (none being the game's own).
bool same(const std::optional<PoseChoice>& a, const std::optional<PoseChoice>& b) {
    return a.has_value() == b.has_value()
           && (!a || (a->sequence == b->sequence && a->frame == b->frame));
}

// Writes `pose` over the hero's joints in `palette` from `start`, as far as both reach.
void write(std::vector<Columns>& palette, int start, int joints, const std::vector<Columns>& pose) {
    // Each joint both have.
    for (int j = 0; j < joints && static_cast<std::size_t>(j) < pose.size(); ++j) {
        const std::size_t at = static_cast<std::size_t>(start) + static_cast<std::size_t>(j);

        // Inside the palette.
        if (at < palette.size()) {
            palette[at] = pose[static_cast<std::size_t>(j)];
        }
    }
}

// Keeps the new tick `kept`'s pose of the hero at `hero` (`joints` from `start` in its palette) as
// the game's own, and starts the drawn pose there when none was drawn yet.
void keep_game_pose(const Kept& kept, std::uint32_t hero, int start, int joints) {
    g_pose.frame = kept.frame;
    g_pose.hero = hero;
    g_pose.game.assign(
        kept.palette.begin() + start,
        kept.palette.begin() + std::min<std::size_t>(start + joints, kept.palette.size())
    );

    // No pose drawn yet: the blend starts from the game's.
    if (g_pose.drawn.size() != g_pose.game.size()) {
        g_pose.drawn = g_pose.game;
    }
}

// Returns the pose the blend goes to for the hero at `hero`: `choice`, or the game's own when none
// is asked or it cannot be read.
std::vector<Columns> target_pose(std::uint32_t hero, const std::optional<PoseChoice>& choice) {
    // A pose asked for, or the game's own to go back to.
    std::vector<Columns> target = choice ? posed(hero, *choice) : g_pose.game;

    // Unreadable: the game's own.
    if (target.size() != g_pose.game.size()) {
        target = g_pose.game;
    }

    return target;
}

// Returns the pose the blend shows now on its way from g_pose.from to `target`.
std::vector<Columns> blended(const std::vector<Columns>& target) {
    // Smoothstep: no jump where the blend starts or stops.
    const float t = g_pose.t * g_pose.t * (3.0f - 2.0f * g_pose.t);
    std::vector<Columns> pose = target;

    // Part way: each column between where it was and where it goes.
    if (t < 1.0f && g_pose.from.size() == target.size()) {
        // Each joint's sixteen numbers.
        for (std::size_t j = 0; j < pose.size(); ++j) {
            // Each number.
            for (std::size_t k = 0; k < 16; ++k) {
                pose[j][k] = g_pose.from[j][k] + (target[j][k] - g_pose.from[j][k]) * t;
            }
        }
    }

    return pose;
}

}  // namespace

int hero_pose_count() {
    return g_count.load(std::memory_order_relaxed);
}

void pose_hero(Kept& kept, std::optional<PoseChoice> choice, float seconds) {
    const auto i = hero_of(kept);

    // No hero: nothing to pose.
    if (!i || *i >= kept.addresses.size()) {
        g_count.store(0, std::memory_order_relaxed);
        g_pose.to.reset();
        g_pose.t = 1.0f;
        return;
    }

    const std::uint32_t hero = kept.addresses[*i];
    // The hero's class, at moby +0x24 (seen in game code: MobyAnimEval).
    const std::uint32_t cls = read<std::uint32_t>(ram(), hero + 0x24) & kAddress;

    g_count.store(readable_poses(hero, cls), std::memory_order_relaxed);

    // Nothing asked and nothing to give back.
    if (!choice && !g_pose.to && g_pose.t >= 1.0f) {
        return;
    }

    const int start = kept.live[*i].palette;
    const int joints = kept.joints[*i];

    // A new tick: its own pose is the game's to give back.
    if (kept.frame != g_pose.frame || hero != g_pose.hero) {
        keep_game_pose(kept, hero, start, joints);
    }

    // A new pose asked for: the blend starts from the one drawn.
    if (!same(choice, g_pose.to)) {
        g_pose.from = g_pose.drawn;
        g_pose.to = choice;
        g_pose.t = 0.0f;
    }

    g_pose.t = std::min(1.0f, g_pose.t + std::max(seconds, 0.0f) / kBlendSeconds);
    const std::vector<Columns> pose = blended(target_pose(hero, choice));

    g_pose.drawn = pose;
    write(kept.palette, start, joints, pose);

    // The last tick's pose too, so a frame between ticks keeps it.
    for (const auto& [key, place] : kept.prev_poses) {
        // The hero's, by his address.
        if (static_cast<std::uint32_t>(key) == hero) {
            write(kept.prev_palette, place.first, std::min(place.second, joints), pose);
        }
    }

    // Back at the game's own and settled: nothing more to do until asked.
    if (!choice && g_pose.t >= 1.0f) {
        g_pose.to.reset();
    }
}

}  // namespace openrac::frontend
