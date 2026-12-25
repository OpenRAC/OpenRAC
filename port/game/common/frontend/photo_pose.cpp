// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's poses (photo_pose.h): the hero's sequences read from his class in game memory, a
// frame of one evaluated to joint matrices, and the blend between poses. Game thread only, but for
// hero_pose_count.

#include "game/common/frontend/photo_pose.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <span>
#include <vector>

#include "game/common/frontend/photo_hide.h"
#include "game/common/frontend/photo_items.h"
#include "openrac/game_host.h"
#include "openrac/memory.h"
#include "polaris/features/scene/moby_pose.h"

namespace openrac::frontend {
namespace {

// One joint's matrix, as the kept scene holds it.
using Columns = scene::LevelScene::JointColumns;

constexpr float kBlendSeconds = 0.35f;  // a change of pose

// The address bits of a pointer in game memory; the top three pick a view of it (assumed).
constexpr std::uint32_t kAddress = 0x1FFFFFFFu;

// A moby on the hero (his helmet, Clank) as the game had it in the kept tick.
struct KeptItem {
    std::uint32_t address = 0;            // the moby's address
    photo_items::Posed game;              // its matrix and pose then
    std::array<float, 4> sphere{};        // its bounding sphere then, in the world
    std::optional<photo_items::Item> on;  // the hero's joint it is on, none when it is loose
    std::vector<std::size_t> quads;       // the effect quads that are its own (Clank's lamp's glow)
};

// The pose drawn last, the game's own under it, and the blend between two.
struct PoseState {
    std::uint64_t frame = ~0ull;   // the kept tick `game` was read from
    std::uint32_t hero = 0;        // the hero's address then
    std::vector<Columns> game;     // the game's own pose of that tick
    std::vector<Columns> from;     // the pose a blend starts from
    std::vector<Columns> drawn;    // the pose drawn last
    std::optional<PoseChoice> to;  // the pose a blend goes to (none: the game's)
    float t = 1.0f;                // 0 to 1: the blend, done at 1
    std::vector<KeptItem> items;   // the mobys on the hero in that tick
    std::vector<renderer::EffectQuad> effects;  // that tick's effect quads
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

// `pose`'s matrices as frame.cpp lays them out (columns; translation in mesh units).
std::vector<Columns> to_columns(const std::vector<assets::rac1::JointMatrix>& pose) {
    std::vector<Columns> out;

    out.reserve(pose.size());

    // Each joint.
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

    return to_columns(scene::moby_palette(bytes, hero, keys));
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

// Writes `pose` over the last tick's pose of the moby at `address`, so a frame between ticks keeps
// it.
void write_last_pose(Kept& kept, std::uint32_t address, const std::vector<Columns>& pose) {
    // Each model it was drawn as.
    for (const auto& [key, place] : kept.prev_poses) {
        // The moby's, by its address.
        if (static_cast<std::uint32_t>(key) == address) {
            write(kept.prev_palette, place.first, place.second, pose);
        }
    }
}

// Returns the skinning matrices of the live moby at place `n` in `kept`; empty for an unposed one.
std::vector<Columns> palette_of(const Kept& kept, std::size_t n) {
    const int first = kept.live[n].palette;
    const int joints = n < kept.joints.size() ? kept.joints[n] : 0;

    // Not posed, or past the palette's end.
    if (first < 0 || joints <= 0
        || static_cast<std::size_t>(first) + static_cast<std::size_t>(joints)
               > kept.palette.size()) {
        return {};
    }

    const auto begin = kept.palette.begin() + first;

    return {begin, begin + joints};
}

// Finds the mobys on the hero in the new tick `kept`, and the joint of his each is on. `hero` is
// his place in `kept`.
std::vector<KeptItem> items_on_hero(const Kept& kept, std::size_t hero) {
    std::vector<KeptItem> items;

    // The game does not list them: only his body is posed.
    if (openrac_game_front_end == nullptr || openrac_game_front_end->hero_mobys == nullptr) {
        return items;
    }

    std::array<gaddr, 32> mobys{};  // more than a hero's seven items and his extras need
    const std::size_t count = std::min<std::size_t>(
        openrac_game_front_end->hero_mobys(mobys.data(), mobys.size()), mobys.size()
    );
    const std::uint32_t body = kept.addresses[hero];

    const photo_items::Posed posed_hero{
        kept.live[hero].matrix, to_columns(scene::moby_pose_matrices(ram(), body)), {}
    };
    std::vector<photo_items::Item> carriers;
    std::vector<photo_items::Posed> carrier_poses;

    // Each listed moby, carriers before what they carry (Clank before his lamp).
    for (const gaddr moby : std::span(mobys).first(count)) {
        const auto address = static_cast<std::uint32_t>(moby);
        const auto at = std::find(kept.addresses.begin(), kept.addresses.end(), address);
        const auto n = static_cast<std::size_t>(at - kept.addresses.begin());

        // The body itself, or one that is not drawn.
        if (address == body || n >= kept.live.size()) {
            continue;
        }

        const scene::Instance& live = kept.live[n];

        KeptItem item{address, {live.matrix, {}, palette_of(kept, n)}, live.world_sphere, {}, {}};

        // An unposed one has no joints of its own.
        if (!item.game.palette.empty()) {
            item.game.joints = to_columns(scene::moby_pose_matrices(ram(), address));
        }

        item.on = photo_items::find_item(posed_hero, item.game, carriers, carrier_poses);

        // One on the hero can carry others.
        if (item.on) {
            carriers.push_back(*item.on);
            carrier_poses.push_back(item.game);
        }

        items.push_back(std::move(item));
    }

    return items;
}

// Gives each effect quad of the new tick `kept` that belongs to one of `items` to it: to the
// smallest that takes it, as Clank's sphere has his lamp's glow in it too.
void find_quads(const Kept& kept, std::vector<KeptItem>& items) {
    std::vector<std::uint32_t> drawn = kept.addresses;

    std::sort(drawn.begin(), drawn.end());
    std::vector<HiddenMobys> alone;  // each item as the only one hidden

    alone.reserve(items.size());

    // One set an item, for every quad's test.
    for (const KeptItem& item : items) {
        alone.push_back({{item.address}, {item.sphere}, drawn});
    }

    // Each quad.
    for (std::size_t q = 0; q < kept.effects.size(); ++q) {
        KeptItem* owner = nullptr;

        // Each item on the hero.
        for (std::size_t i = 0; i < items.size(); ++i) {
            KeptItem& item = items[i];
            const bool smaller = owner == nullptr || item.sphere[3] < owner->sphere[3];

            // The quad is on it, as when photo mode hides it.
            if (item.on && smaller && hides_quad(alone[i], kept.effects[q])) {
                owner = &item;
            }
        }

        // An effect of the world, or of the hero's body, has none.
        if (owner != nullptr) {
            owner->quads.push_back(q);
        }
    }
}

// Moves `item`'s effect quads in `kept` as far as its middle moved, to `sphere`.
void write_quads(Kept& kept, const KeptItem& item, const std::array<float, 4>& sphere) {
    // Each of its quads, from where the game had it.
    for (const std::size_t q : item.quads) {
        // The list is the same tick's.
        if (q >= kept.effects.size() || q >= g_pose.effects.size()) {
            continue;
        }

        // Its four corners: it keeps facing as the game drew it.
        for (std::size_t c = 0; c < 4; ++c) {
            // Their x, y and z.
            for (std::size_t axis = 0; axis < 3; ++axis) {
                kept.effects[q].corner[c][axis] =
                    g_pose.effects[q].corner[c][axis] + sphere[axis] - item.sphere[axis];
            }
        }
    }
}

// Returns `item`'s bounding sphere with its moby moved to `matrix`.
std::array<float, 4> moved_sphere(const KeptItem& item, const renderer::Mat4& matrix) {
    const auto back = renderer::inverse_affine(item.game.matrix);

    // A moby of no size keeps the sphere it had.
    if (!back) {
        return item.sphere;
    }

    const renderer::Mat4 move = renderer::multiply(matrix, *back);
    const auto centre =
        renderer::transform_point(move, {item.sphere[0], item.sphere[1], item.sphere[2]});

    return {centre[0], centre[1], centre[2], item.sphere[3]};
}

// Writes `item` into `kept` as `drawn`, in the frame of the hero at place `hero`: this tick's and
// the last's, so a frame between ticks keeps it on him.
void write_item(
    Kept& kept, std::size_t hero, const KeptItem& item, const photo_items::Drawn& drawn
) {
    const renderer::Mat4 matrix = renderer::multiply(kept.live[hero].matrix, drawn.place);

    // Each time it is drawn.
    for (std::size_t n = 0; n < kept.live.size() && n < kept.addresses.size(); ++n) {
        // Only this moby's.
        if (kept.addresses[n] != item.address) {
            continue;
        }

        kept.live[n].matrix = matrix;
        kept.live[n].world_sphere = moved_sphere(item, matrix);

        // Its joints, where it has any.
        if (kept.live[n].palette >= 0 && n < kept.joints.size()) {
            write(kept.palette, kept.live[n].palette, kept.joints[n], drawn.palette);
        }
    }

    write_quads(kept, item, moved_sphere(item, matrix));

    const auto hero_before = kept.prev_matrices.find(kept.addresses[hero]);
    const auto before = kept.prev_matrices.find(item.address);

    // Both were there the last tick.
    if (hero_before != kept.prev_matrices.end() && before != kept.prev_matrices.end()) {
        before->second = renderer::multiply(hero_before->second, drawn.place);
        kept.prev_spheres[item.address] = moved_sphere(item, before->second);
    }

    write_last_pose(kept, item.address, drawn.palette);
}

// Moves what the hero at place `hero` wears and holds with the pose drawn now. `settled`: his own
// pose is back, so each goes exactly where the game had it.
void write_items(Kept& kept, std::size_t hero, bool settled) {
    const auto moves = photo_items::joint_moves(g_pose.game, g_pose.drawn);

    // Each one that is on a joint of his.
    for (const KeptItem& item : g_pose.items) {
        // A loose one (a thrown wrench) is left alone.
        if (!item.on) {
            continue;
        }

        photo_items::Drawn drawn{item.on->place, item.game.palette};

        // In a pose, or on the way back from one.
        if (!settled) {
            drawn = photo_items::move_item(*item.on, item.game.palette, moves);
        }

        write_item(kept, hero, item, drawn);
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
        g_pose.items = items_on_hero(kept, *i);
        g_pose.effects = kept.effects;
        find_quads(kept, g_pose.items);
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

    write_last_pose(kept, hero, pose);
    write_items(kept, *i, !choice && g_pose.t >= 1.0f);

    // Back at the game's own and settled: nothing more to do until asked.
    if (!choice && g_pose.t >= 1.0f) {
        g_pose.to.reset();
    }
}

}  // namespace openrac::frontend
