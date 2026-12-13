// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mods' interface, area "system": the api_<member> functions of the openrac_api members
// sdk/api/members.tsv puts in this area, and what only they use.

#include "mod_api/internal.h"

using namespace openrac;

namespace openrac::mods::detail {

namespace {

// The data packs a party has to agree on: stack.json's layers that change the game, once. The
// strings live as long as the program (the SDK's openrac_pack_entry says so).
struct PackEntry {
    std::string id;            // The layer's id.
    std::string name;          // The layer's name, or its id when it has none.
    std::string version;       // The layer's version, or empty.
    std::uint32_t digest = 0;  // The first 8 hex digits of the layer's hash; 0 for none.
};

// Returns the data packs of the host's stack.json that change the game, read again only when
// the stack's path changes. Game thread.
const std::vector<PackEntry>& stacked_packs() {
    // The packs read, and the stack file they were read from.
    static std::vector<PackEntry> packs;
    static std::filesystem::path read;

    // No host, or the same stack as last time: the packs read then stand.
    if (g_host == nullptr || g_host->stack == read) {
        return packs;
    }

    read = g_host->stack;
    packs.clear();
    json::Value stack;
    std::string error;

    // No stack file: no packs.
    if (read.empty() || !std::filesystem::exists(read)) {
        return packs;
    }

    // A stack that cannot be read gives no packs, with a warning.
    if (!json::parse_file(read.string(), stack, error) || !stack["layers"].is_array()) {
        log::warn(
            "mods: {} cannot be read ({}): no data packs for a party to compare",
            log::tidy(read.string()),
            error
        );
        return packs;
    }

    // Each layer that changes the game is one pack, in the stack's order.
    for (const json::Value& layer : stack["layers"].items()) {
        // Layers that change only looks, and layers without an id, are left out.
        if (!layer["gameplay"].boolean() || !layer["id"].is_string()) {
            continue;
        }

        PackEntry pack;

        pack.id = layer["id"].string();
        pack.name = layer["name"].is_string() ? layer["name"].string() : pack.id;
        pack.version = layer["version"].is_string() ? layer["version"].string() : "";

        // The hash's first bytes: what a party compares of it. A stack from before them has none.
        if (layer["digest"].is_string() && layer["digest"].string().size() >= 8) {
            pack.digest = static_cast<std::uint32_t>(
                std::strtoul(layer["digest"].string().substr(0, 8).c_str(), nullptr, 16)
            );
        }

        packs.push_back(std::move(pack));
    }

    return packs;
}

}  // namespace

int api_packs_info(openrac_packs_info* out) {
    // The mod's struct must be at least this interface's.
    if (out == nullptr || out->size < sizeof(openrac_packs_info) || g_host == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // A 32-bit FNV-1a hash: 2166136261 is its offset basis, 16777619 its prime.
    std::uint32_t hash = 2166136261u;

    // Mixes in one text and then a 0xFF byte, which no UTF-8 text holds, to end it.
    const auto mix = [&hash](std::string_view text) {
        // One FNV-1a step a byte.
        for (const char c : text) {
            hash = (hash ^ static_cast<std::uint8_t>(c)) * 16777619u;
        }

        hash = (hash ^ 0xFFu) * 16777619u;
    };
    const std::vector<PackEntry>& packs = stacked_packs();

    // Every pack's id, version and digest, in the stack's order.
    for (const PackEntry& pack : packs) {
        mix(pack.id);
        mix(pack.version);
        mix(std::to_string(pack.digest));
    }

    out->count = static_cast<std::int32_t>(packs.size());
    out->digest = hash;

    return OPENRAC_HOOK_OK;
}

int api_packs_entry(int index, openrac_pack_entry* out) {
    const std::vector<PackEntry>& packs = stacked_packs();
    // The size of the struct as a mod built before `name` has it.
    constexpr std::size_t kWithoutName = offsetof(openrac_pack_entry, name);

    // A struct too small, or no such pack.
    if (out == nullptr || out->size < kWithoutName || index < 0
        || static_cast<std::size_t>(index) >= packs.size()) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const PackEntry& pack = packs[static_cast<std::size_t>(index)];

    out->id = pack.id.c_str();
    out->version = pack.version.c_str();
    out->digest = pack.digest;

    // The name only for a mod whose struct has it.
    if (out->size >= sizeof(openrac_pack_entry)) {
        out->name = pack.name.c_str();
    }

    return OPENRAC_HOOK_OK;
}

int api_clipboard_set(const char* text) {
    // No text, or a host without a clipboard.
    if (text == nullptr || g_host == nullptr || g_host->set_clipboard == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // The host answers false when the clipboard refuses.
    return g_host->set_clipboard(text) ? OPENRAC_HOOK_OK : OPENRAC_HOOK_UNKNOWN;
}

int api_open_link(const char* url) {
    // Only the links is_mod_code_link allows, on a host that can open them.
    if (url == nullptr || !is_mod_code_link(url) || g_host == nullptr
        || g_host->open_url == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // The host answers false when no browser opens it.
    return g_host->open_url(url) ? OPENRAC_HOOK_OK : OPENRAC_HOOK_UNKNOWN;
}

}  // namespace openrac::mods::detail
