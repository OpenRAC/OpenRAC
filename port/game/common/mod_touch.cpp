// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mods' touch requests (mod_touch.h): one table behind a lock, which the mods' calls fill and
// the window's pad copies out with snapshot().

#include "mod_touch.h"

#include <algorithm>
#include <format>
#include <fstream>
#include <iterator>
#include <mutex>

#include "common/json.h"

namespace openrac::mods::touch {
namespace {

// A context a mod pushed over the game's.
struct Pushed {
    // The mod that pushed it.
    std::string mod;
    // The context's name.
    std::string context;
};

// An icon a mod gave.
struct Icon {
    // The mod that gave it.
    std::string mod;
    // The name the sets use for it.
    std::string name;
    // The SVG text.
    std::string svg;
};

// Everything the mods asked of the pad.
//
// The mods' calls write it and the window's pad reads it, each under `lock`.
struct State {
    // Guards every member below.
    std::mutex lock;
    // Grows when a set or an icon changes, so the pad knows to reload them.
    unsigned generation = 0;
    // Mod and JSON of each set, in the order given.
    std::vector<std::pair<std::string, std::string>> sets;
    // One icon per name; the latest wins.
    std::vector<Icon> icons;
    // The contexts in push order; the last one shows.
    std::vector<Pushed> pushed;
    // The hints up now, with the mod that asked each.
    std::vector<std::pair<std::string, std::string>> hints;  // mod, hint
};

// Returns the one table, made on first use.
State& state() {
    static State s;

    return s;
}

// Reads the whole file at `path` into `out`; false when it cannot be opened.
bool read_text(const std::filesystem::path& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);

    // A file that is missing or cannot be opened gives no text.
    if (!in) {
        return false;
    }

    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());

    return true;
}

// A path inside the mod: relative, with /, no empty, "." or ".." part.
bool inside(std::string_view p) {
    // An absolute path, a Windows separator or a drive letter could leave the mod's folder.
    if (p.empty() || p.front() == '/' || p.find('\\') != std::string_view::npos
        || p.find(':') != std::string_view::npos) {
        return false;
    }

    std::size_t start = 0;

    // Walks the parts between slashes; it ends past the last part.
    while (start <= p.size()) {
        const std::size_t end = std::min(p.find('/', start), p.size());
        const std::string_view part = p.substr(start, end - start);

        // An empty part or a "." or ".." could name a path outside the mod.
        if (part.empty() || part == "." || part == "..") {
            return false;
        }

        start = end + 1;
    }

    return true;
}

}  // namespace

bool load_file(
    std::string_view mod,
    const std::filesystem::path& root,
    std::string_view file,
    std::string& error
) {
    std::string text;

    // A file outside the mod's folder is refused like one that is missing.
    if (!inside(file) || !read_text(root / std::filesystem::path(std::string(file)), text)) {
        error = std::format("{}: touch file {} cannot be read", mod, file);
        return false;
    }

    json::Value doc;

    // A file that is not JSON names the file in the error.
    if (!json::parse(text, doc, error)) {
        error = std::format("{}: {}: {}", mod, file, error);
        return false;
    }

    // A file with no "contexts" object is not a set, and its icons are not taken.
    if (!define(mod, text, error)) {
        return false;
    }

    error.clear();

    // Each icon is read on its own, so one bad icon leaves the rest.
    for (const auto& [name, path] : doc["icons"].members()) {
        std::string svg;
        std::string e;

        // An icon must be an .svg file inside the mod; a bad one adds a line to `error`.
        if (!path.is_string() || !inside(path.string()) || !path.string().ends_with(".svg")
            || !read_text(root / std::filesystem::path(path.string()), svg)
            || !icon(mod, name, svg, e)) {
            error += std::format(
                "{}{}: touch icon {} cannot be read", error.empty() ? "" : "; ", mod, name
            );
        }
    }

    return true;
}

bool define(std::string_view mod, std::string_view json, std::string& error) {
    json::Value doc;

    // Text that is not JSON is not a set.
    if (!json::parse(json, doc, error)) {
        error = std::format("{}: touch set: {}", mod, error);
        return false;
    }

    // A set's actions sit under "contexts"; their checks wait for the pad.
    if (!doc["contexts"].is_object()) {
        error = std::format("{}: touch set: no \"contexts\" object", mod);
        return false;
    }

    State& s = state();
    const std::lock_guard guard(s.lock);

    s.sets.emplace_back(std::string(mod), std::string(json));
    ++s.generation;

    return true;
}

bool icon(std::string_view mod, std::string_view name, std::string_view svg, std::string& error) {
    // A nameless icon could not be named by a set, and text with no <svg tag is not an SVG.
    if (name.empty() || svg.find("<svg") == std::string_view::npos) {
        error = std::format("{}: touch icon {}: not an SVG", mod, name);
        return false;
    }

    State& s = state();
    const std::lock_guard guard(s.lock);

    std::erase_if(s.icons, [&](const Icon& i) { return i.name == name; });
    s.icons.push_back(Icon{std::string(mod), std::string(name), std::string(svg)});
    ++s.generation;

    return true;
}

void push(std::string_view mod, std::string_view context) {
    State& s = state();
    const std::lock_guard guard(s.lock);

    std::erase_if(s.pushed, [&](const Pushed& p) { return p.mod == mod; });

    // An empty context gives the game's context back, so only the old push goes.
    if (!context.empty()) {
        s.pushed.push_back(Pushed{std::string(mod), std::string(context)});
    }
}

void hint(std::string_view mod, std::string_view hint, bool on) {
    State& s = state();
    const std::lock_guard guard(s.lock);

    std::erase_if(s.hints, [&](const auto& h) { return h.first == mod && h.second == hint; });

    // A hint turned off, or an empty one, is only taken down.
    if (on && !hint.empty()) {
        s.hints.emplace_back(std::string(mod), std::string(hint));
    }
}

Snapshot snapshot(unsigned known) {
    State& s = state();
    const std::lock_guard guard(s.lock);
    Snapshot out;

    out.generation = s.generation;
    out.files = known != s.generation;

    // The sets and icons are copied only when the caller's copy is out of date.
    if (out.files) {
        out.sets = s.sets;

        // The pad needs only each icon's name and SVG, not the mod that gave it.
        for (const Icon& i : s.icons) {
            out.icons.emplace_back(i.name, i.svg);
        }
    }

    // The context pushed last shows; none pushed leaves the game's.
    out.context = s.pushed.empty() ? std::string() : s.pushed.back().context;

    // Two mods asking the same hint show it once.
    for (const auto& [mod, h] : s.hints) {
        // A hint already listed by another mod is not added twice.
        if (std::find(out.hints.begin(), out.hints.end(), h) == out.hints.end()) {
            out.hints.push_back(h);
        }
    }

    return out;
}

void forget(std::string_view mod) {
    State& s = state();
    const std::lock_guard guard(s.lock);
    const std::size_t before = s.sets.size() + s.icons.size();

    std::erase_if(s.sets, [&](const auto& p) { return p.first == mod; });
    std::erase_if(s.icons, [&](const Icon& i) { return i.mod == mod; });
    std::erase_if(s.pushed, [&](const Pushed& p) { return p.mod == mod; });
    std::erase_if(s.hints, [&](const auto& h) { return h.first == mod; });

    // The pad reloads its sets and icons only when the mod had some.
    if (s.sets.size() + s.icons.size() != before) {
        ++s.generation;
    }
}

void clear() {
    State& s = state();
    const std::lock_guard guard(s.lock);
    const bool had = !s.sets.empty() || !s.icons.empty();

    s.sets.clear();
    s.icons.clear();
    s.pushed.clear();
    s.hints.clear();

    // The pad reloads its sets and icons only when there were some.
    if (had) {
        ++s.generation;
    }
}

}  // namespace openrac::mods::touch
