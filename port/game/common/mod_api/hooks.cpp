// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mods' interface, area "hooks": the api_<member> functions of the openrac_api members
// sdk/api/members.tsv puts in this area, and what only they use.

#include "mod_api/internal.h"

using namespace openrac;

namespace openrac::mods::detail {

namespace {

// A hook point's signature as asked for: i32 and u32 are one, of the same width and passed the same
// way, and the discs' prototypes differ in them (docs/port/MODS.md, section 4).
std::string hook_signature_form(std::string signature) {
    // Every i32 becomes u32, so the two spellings compare equal.
    for (size_t at = signature.find("i32"); at != std::string::npos;
         at = signature.find("i32", at)) {
        signature[at] = 'u';
    }

    return signature;
}

// Fails `mod`'s load when `signature` is not the hook point `p`'s, i32 and u32 alike, saying
// why. Returns whether it did.
bool refuse_signature(
    openrac_mod& mod, const HookPoint& p, const char* name, const char* signature
) {
    // A missing signature never matches; else the two compare in one spelling.
    if (signature != nullptr
        && hook_signature_form(p.signature) == hook_signature_form(signature)) {
        return false;
    }

    mod.hook_refused = true;
    mod.failure = std::format(
        "hook point {} is {} here, not {}",
        name,
        p.signature,
        signature != nullptr ? signature : "(none)"
    );

    return true;
}

// Warns when `mod`'s manifest's "hooks" does not list the hook point `id`, asked for as `name`.
// The hook is taken all the same: the manifest should list what the mod takes.
void warn_unlisted_hook(const openrac_mod& mod, const char* id, const char* name) {
    // A hook the manifest's "hooks" names, by id or alias.
    const auto listed = [&](const std::string& h) {
        return std::strcmp(hook_id(*g_host, h.c_str()), id) == 0;
    };

    // Taken all the same, with a warning: the manifest should list what the mod takes.
    if (std::none_of(mod.manifest.hooks.begin(), mod.manifest.hooks.end(), listed)) {
        log::warn(
            "mod {} takes hook point {}, which its manifest's \"hooks\" does not list", mod.id, name
        );
    }
}

}  // namespace

int api_hook(
    openrac_mod* mod, const char* name, const char* signature, void* replacement, void** original
) {
    // Hooks are taken only during the mod's own load.
    if (mod == nullptr || mod != g_loading || g_host == nullptr) {
        return OPENRAC_HOOK_TOO_LATE;
    }

    // A name, a replacement and a place for the original are all needed.
    if (name == nullptr || replacement == nullptr || original == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // Asked for by its id or any alias (an earlier name, a symbol): the hook point's id decides.
    const char* id = hook_id(*g_host, name);

    // The first of the game's hook points with that id is the one taken.
    for (int i = 0; i < g_host->hook_count; ++i) {
        const HookPoint& p = g_host->hooks[i];

        // A point without a name, or another point.
        if (p.name == nullptr || std::strcmp(hook_id(*g_host, p.name), id) != 0) {
            continue;
        }

        // The mod's signature must be the point's, i32 and u32 alike; else the mod's load fails.
        if (refuse_signature(*mod, p, name, signature)) {
            return OPENRAC_HOOK_SIGNATURE;
        }

        // Detours' way: the replacement gets what was there (an earlier mod's, or the game's C).
        // NOLINTNEXTLINE(misc-const-correctness): handed back through `original` and kept in `taken`, both void*
        void* before = *p.slot;

        *original = before != nullptr ? before : p.original;
        mod->taken.emplace_back(p.slot, before);
        *p.slot = replacement;
        mod->hooks.emplace_back(id);
        warn_unlisted_hook(*mod, id, name);
        return OPENRAC_HOOK_OK;
    }

    // No hook point of that name in this game: the mod's load fails.
    mod->hook_refused = true;
    mod->failure = std::format(
        "this OpenRAC has no hook point {} for {}/{}", name, g_host->game, g_host->version
    );

    return OPENRAC_HOOK_UNKNOWN;
}

int api_on_frame(openrac_mod* mod, openrac_frame_fn fn, void* user) {
    // Taken only during the mod's own load, with a callback.
    if (mod == nullptr || mod != g_loading || fn == nullptr) {
        return OPENRAC_HOOK_TOO_LATE;
    }

    g_frames.push_back({fn, user, mod});

    return OPENRAC_HOOK_OK;
}

int api_on_tick_boundary(openrac_mod* mod, openrac_tick_boundary_fn fn, void* user) {
    // Taken only during the mod's own load, with a callback.
    if (mod == nullptr || mod != g_loading || fn == nullptr) {
        return OPENRAC_HOOK_TOO_LATE;
    }

    g_tick_boundaries.push_back({fn, user, mod});

    return OPENRAC_HOOK_OK;
}

const HookPoint* find_hook_point(const char* name) {
    // No game yet, or no name: nothing to find.
    if (g_host == nullptr || name == nullptr) {
        return nullptr;
    }

    const char* id = hook_id(*g_host, name);

    // The first of the game's points whose id is the name's id.
    for (int i = 0; i < g_host->hook_count; ++i) {
        const HookPoint& p = g_host->hooks[i];

        // A point with a name and the same id.
        if (p.name != nullptr && std::strcmp(hook_id(*g_host, p.name), id) == 0) {
            return &p;
        }
    }

    return nullptr;
}

// A hook point's entry (1.21): found as api_hook finds it, by its id or any alias, and its
// signature compared as api_hook compares it. The entry is the function the game calls by the
// point's symbol, hooks.c's, which goes through the slot: the mods' replacements, then the game's.
void* api_hook_entry(const char* name, const char* signature) {
    // Without a signature nothing can be compared, so nothing is found.
    const HookPoint* p = signature != nullptr ? find_hook_point(name) : nullptr;

    // No such point, one with no symbol, or a signature that differs.
    if (p == nullptr || p->symbol == nullptr
        || hook_signature_form(p->signature) != hook_signature_form(signature)) {
        return nullptr;
    }

    return reinterpret_cast<void*>(openrac_guest_function_named(p->symbol));
}

int api_on_pad(openrac_mod* mod, openrac_pad_fn fn, void* user) {
    // Taken only during the mod's own load, with a callback.
    if (mod == nullptr || mod != g_loading || fn == nullptr) {
        return OPENRAC_HOOK_TOO_LATE;
    }

    g_pads.push_back({fn, user, mod});

    return OPENRAC_HOOK_OK;
}

// openrac_api.on_play_query. Since 1.40. Registrations disappear on unload/load failure.
int api_on_play_query(openrac_mod* mod, std::uint32_t kinds, openrac_play_query_fn fn, void* user) {
    // Taken only during the mod's own load, with a callback.
    if (mod == nullptr || mod != g_loading || fn == nullptr) {
        return OPENRAC_HOOK_TOO_LATE;
    }

    // Play queries are offered in Going Commando alone; the other games refuse them.
    if (g_host == nullptr || std::string_view(g_host->game) != "rac2") {
        return OPENRAC_HOOK_UNKNOWN;
    }

    return g_play_queries.add(mod, kinds, fn, user);
}

}  // namespace openrac::mods::detail
