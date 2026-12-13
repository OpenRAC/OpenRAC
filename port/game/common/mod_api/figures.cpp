// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mods' interface, area "figures": the api_<member> functions of the openrac_api members
// sdk/api/members.tsv puts in this area, and what only they use.

#include "mod_api/internal.h"

using namespace openrac;

namespace openrac::mods::detail {

int api_figure_create(openrac_mod* mod) {
    std::int32_t level = -1;

    // A figure is a moby of the level, so there must be a level.
    if (mod == nullptr || !in_level(phase_now(&level))) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // Figures gone with an earlier level make room.
    for (Figure& f : g_figures) {
        // A figure of a mod whose level has gone.
        if (f.mod != nullptr && !live(f)) {
            f = Figure{};
        }
    }

    // The first free slot takes the new figure; its index is the figure's id.
    for (std::size_t i = 0; i < g_figures.size(); ++i) {
        // A slot in use.
        if (g_figures[i].mod != nullptr) {
            continue;
        }

        const gaddr moby = g_play->figure_spawn();

        // The level's pool is full.
        if (moby == 0) {
            return OPENRAC_HOOK_UNKNOWN;
        }

        g_figures[i] = {mod, moby, g_play->loads()};
        return static_cast<int>(i);
    }

    // Every slot is in use (OPENRAC_FIGURES_MAX for all mods).
    return OPENRAC_HOOK_UNKNOWN;
}

int api_figure_pose(openrac_mod* mod, int id, const openrac_pose* pose) {
    const Figure* f = own_figure(mod, id);

    // Not the mod's figure, or a pose struct older than this interface's.
    if (f == nullptr || pose == nullptr || pose->size < sizeof(openrac_pose)) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // The pose's fields from `level` on are the game's pose, field for field.
    openrac_game_pose p{};

    std::memcpy(&p, &pose->level, sizeof p);
    g_play->figure_pose(f->moby, &p);

    return OPENRAC_HOOK_OK;
}

int api_figure_remove(openrac_mod* mod, int id) {
    Figure* f = own_figure(mod, id);

    // Not the mod's figure.
    if (f == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    g_play->figure_remove(f->moby);
    *f = Figure{};

    return OPENRAC_HOOK_OK;
}

int api_figure_slot(openrac_mod* mod, int id) {
    // A game that cannot tell slots answers -1.
    if (g_play == nullptr || g_play->hero_slot == nullptr) {
        return -1;
    }

    // A negative id asks for the hero's slot.
    if (id < 0) {
        return g_play->hero_slot();
    }

    const Figure* f = own_figure(mod, id);

    // -1 for an id that is not the mod's figure.
    return f != nullptr ? g_play->slot_of(f->moby) : -1;
}

int api_figure_held(openrac_mod* mod, int id, const openrac_held* held) {
    const Figure* f = own_figure(mod, id);

    // Not the mod's figure, an older struct, or a game without held items.
    if (f == nullptr || held == nullptr || held->size < sizeof(openrac_held)
        || g_play->figure_held == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // The fields from `count` on are the game's, field for field; the count is kept in range.
    openrac_game_held h{};

    std::memcpy(&h, &held->count, sizeof h);
    h.count = std::clamp<std::int32_t>(h.count, 0, OPENRAC_GAME_HELD_MAX);
    g_play->figure_held(f->moby, &h);

    return OPENRAC_HOOK_OK;
}

int api_figure_shot(openrac_mod* mod, int id, const openrac_shot* shot) {
    const Figure* f = own_figure(mod, id);

    // Not the mod's figure, an older struct, or a game without shots.
    if (f == nullptr || shot == nullptr || shot->size < sizeof(openrac_shot)
        || g_play->figure_shot == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // The fields from `item` on are the game's, field for field.
    openrac_game_shot s{};

    std::memcpy(&s, &shot->item, sizeof s);

    // The game answers 0 when it cannot fire the shot.
    return g_play->figure_shot(f->moby, &s) != 0 ? OPENRAC_HOOK_OK : OPENRAC_HOOK_UNKNOWN;
}

int api_figure_shot2(openrac_mod* mod, int id, const openrac_shot2* shot) {
    const Figure* f = own_figure(mod, id);

    // Not the mod's figure, an older struct, or a game without these shots.
    if (f == nullptr || shot == nullptr || shot->size < sizeof(openrac_shot2)
        || g_play->figure_shot2 == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // The fields from `item` on are the game's, field for field.
    openrac_game_shot2 s{};

    std::memcpy(&s, &shot->item, sizeof s);

    // The game answers 0 when it cannot fire the shot.
    return g_play->figure_shot2(f->moby, &s) != 0 ? OPENRAC_HOOK_OK : OPENRAC_HOOK_UNKNOWN;
}

}  // namespace openrac::mods::detail
