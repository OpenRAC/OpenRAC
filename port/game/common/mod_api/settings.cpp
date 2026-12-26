// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mods' interface, area "settings": the api_<member> functions of the openrac_api members
// sdk/api/members.tsv puts in this area, and what only they use.

#include "mod_api/internal.h"

using namespace openrac;

namespace openrac::mods::detail {

int api_setting_bool(openrac_mod* mod, const char* key) {
    const SettingValue* v = setting(mod, key, SettingType::Bool, SettingType::Bool);

    // 0 for a key the manifest does not declare as a switch.
    return v != nullptr && v->b ? 1 : 0;
}

int64_t api_setting_int(openrac_mod* mod, const char* key) {
    const SettingValue* v = setting(mod, key, SettingType::Int, SettingType::Int);

    // 0 for a key the manifest does not declare as a whole number.
    return v != nullptr ? v->i : 0;
}

double api_setting_float(openrac_mod* mod, const char* key) {
    const SettingValue* v = setting(mod, key, SettingType::Float, SettingType::Int);

    // 0 for a key the manifest declares as neither kind of number.
    if (v == nullptr) {
        return 0.0;
    }

    // A whole-number setting reads as a float too.
    return v->type == SettingType::Int ? static_cast<double>(v->i) : v->f;
}

const char* api_setting_string(openrac_mod* mod, const char* key) {
    const SettingValue* v = setting(mod, key, SettingType::String, SettingType::Choice);

    // A keybind's value is text as well.
    if (v == nullptr) {
        v = setting(mod, key, SettingType::Keybind, SettingType::Keybind);
    }

    // An empty text, never null, for a key of no text kind.
    return v != nullptr ? v->s.c_str() : "";
}

int api_setting_set_bool(openrac_mod* mod, const char* key, int value) {
    return set_setting(
        mod, key, SettingType::Bool, SettingType::Bool, value != 0 ? "true" : "false"
    );
}

int api_setting_set_int(openrac_mod* mod, const char* key, int64_t value) {
    return set_setting(mod, key, SettingType::Int, SettingType::Int, std::format("{}", value));
}

int api_setting_set_float(openrac_mod* mod, const char* key, double value) {
    // The settings file cannot hold an infinity or a NaN.
    if (!std::isfinite(value)) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    return set_setting(mod, key, SettingType::Float, SettingType::Float, number_text(value));
}

int api_setting_set_string(openrac_mod* mod, const char* key, const char* value) {
    // No text to set.
    if (value == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // A choice, a string or a keybind: whichever the manifest declares.
    if (setting(mod, key, SettingType::Keybind, SettingType::Keybind) != nullptr) {
        return set_setting(mod, key, SettingType::Keybind, SettingType::Keybind, quoted(value));
    }

    return set_setting(mod, key, SettingType::String, SettingType::Choice, quoted(value));
}

int api_on_settings(openrac_mod* mod, openrac_frame_fn fn, void* user) {
    // Taken only during the mod's own load, with a callback.
    if (mod == nullptr || mod != g_loading || fn == nullptr) {
        return OPENRAC_HOOK_TOO_LATE;
    }

    g_settings_callbacks.push_back({fn, user, mod});

    return OPENRAC_HOOK_OK;
}

namespace {

// The setting `setting` of `mod`, or null past its last.
const Setting* setting_at(const openrac_mod* mod, int setting) {
    return mod != nullptr && setting >= 0
                   && static_cast<std::size_t>(setting) < mod->manifest.settings.size()
               ? &mod->manifest.settings[static_cast<std::size_t>(setting)]
               : nullptr;
}

// The setting `key` of `mod`, or null when its manifest has none.
const Setting* setting_named(const openrac_mod& mod, std::string_view key) {
    const auto& declared = mod.manifest.settings;
    const auto it = std::find_if(declared.begin(), declared.end(), [&](const Setting& s) {
        return s.key == key;
    });

    return it != declared.end() ? &*it : nullptr;
}

// Whether `s` is a setting of the running game's.
bool for_this_game(const Setting& s) {
    return g_host == nullptr || setting_for_game(s, g_host->game);
}

// Whether `mod` keeps other mods from setting `s` (mod_settings_lock).
bool locked(const openrac_mod& mod, const Setting& s) {
    return mod.settings_locked || mod.locked_settings.contains(s.key);
}

// The interface's number for a setting's type.
std::uint32_t type_number(SettingType type) {
    // One number for each, whatever the port's own order.
    switch (type) {
        case SettingType::Bool:
            return OPENRAC_SETTING_BOOL;
        case SettingType::Int:
            return OPENRAC_SETTING_INT;
        case SettingType::Float:
            return OPENRAC_SETTING_FLOAT;
        case SettingType::Choice:
            return OPENRAC_SETTING_CHOICE;
        case SettingType::Keybind:
            return OPENRAC_SETTING_KEYBIND;
        case SettingType::String:
        default:
            return OPENRAC_SETTING_STRING;
    }
}

// The openrac_mod_setting_info.flags of `mod`'s setting `s`.
std::uint32_t setting_flags(const openrac_mod& mod, const Setting& s) {
    return (s.min ? OPENRAC_SETTING_HAS_MINIMUM : 0u) | (s.max ? OPENRAC_SETTING_HAS_MAXIMUM : 0u)
           | (s.step ? OPENRAC_SETTING_HAS_STEP : 0u)
           | (locked(mod, s) ? OPENRAC_SETTING_LOCKED : 0u)
           | (settings_live(mod) ? OPENRAC_SETTING_LIVE : 0u)
           | (for_this_game(s) ? 0u : OPENRAC_SETTING_OTHER_GAME);
}

// Reads `text`, as mod_setting gives a value, as a value `s` takes; false when it is not one.
bool value_of_text(const Setting& s, const char* text, SettingValue& out) {
    const bool words = s.type == SettingType::Choice || s.type == SettingType::String
                       || s.type == SettingType::Keybind;
    json::Value v;
    std::string error;

    // A switch and a number are written as JSON writes them; words need their quotes.
    return json::parse(words ? quoted(text) : std::string(text), v, error)
           && setting_value(s, v, out);
}

}  // namespace

// openrac_api.mod_setting_info. Since 1.43.
int api_mod_setting_info(openrac_mod* mod, int index, int setting, openrac_mod_setting_info* out) {
    openrac_mod* owner = loaded_mod(index);
    const Setting* s = setting_at(owner, setting);

    // No such mod or setting, or a struct older than this interface's.
    if (mod == nullptr || s == nullptr || out == nullptr
        || out->size < sizeof(openrac_mod_setting_info)) {
        return OPENRAC_E_UNKNOWN;
    }

    out->type = type_number(s->type);
    out->flags = setting_flags(*owner, *s);
    out->choices = static_cast<std::uint32_t>(s->choices.size());
    out->minimum = s->min.value_or(0.0);
    out->maximum = s->max.value_or(0.0);
    out->step = s->step.value_or(0.0);
    out->max_length = static_cast<std::uint32_t>(s->max_length);
    out->binds = s->type == SettingType::Keybind ? static_cast<std::uint32_t>(s->binds) : 0u;
    out->fallback = owner->setting_texts.insert(setting_text(s->fallback)).first->c_str();
    out->description = s->description.c_str();
    out->section = s->section.c_str();

    return OPENRAC_OK;
}

// openrac_api.mod_setting_choice. Since 1.43.
// NOLINTNEXTLINE(readability-function-size): six parameters, the signature of openrac_api.mod_setting_choice (openrac_mod.h)
int api_mod_setting_choice(
    openrac_mod* mod, int index, int setting, int choice, const char** value, const char** name
) {
    const Setting* s = setting_at(loaded_mod(index), setting);

    // No such setting, or no such choice of it (other types have none).
    if (mod == nullptr || s == nullptr || choice < 0
        || static_cast<std::size_t>(choice) >= s->choices.size()) {
        return OPENRAC_E_UNKNOWN;
    }

    const auto at = static_cast<std::size_t>(choice);

    // The caller may want only one of the two.
    if (value != nullptr) {
        *value = s->choices[at].c_str();
    }

    // Each choice has a name; the manifest requires it.
    if (name != nullptr) {
        *name = s->choice_names[at].c_str();
    }

    return OPENRAC_OK;
}

// openrac_api.mod_setting_set. Since 1.43.
int api_mod_setting_set(openrac_mod* mod, int index, const char* key, const char* value) {
    openrac_mod* owner = loaded_mod(index);

    // A caller, a loaded mod and both texts.
    if (mod == nullptr || owner == nullptr || key == nullptr || value == nullptr) {
        return OPENRAC_E_UNKNOWN;
    }

    const Setting* s = setting_named(*owner, key);
    SettingValue v;

    // A setting of this game that takes the value.
    if (s == nullptr || !for_this_game(*s) || !value_of_text(*s, value, v)) {
        return OPENRAC_E_UNKNOWN;
    }

    // Its own, as setting_set_* sets it.
    if (owner == mod) {
        return set_setting(mod, key, s->type, s->type, setting_literal(*s, v));
    }

    // The mod wants no other to change it.
    if (locked(*owner, *s)) {
        return OPENRAC_HOOK_REFUSED;
    }

    return set_other_setting(*owner, *s, v);
}

// openrac_api.mod_settings_lock. Since 1.43.
int api_mod_settings_lock(openrac_mod* mod, const char* key) {
    // Decided during the mod's own load, before another can ask.
    if (mod == nullptr || mod != g_loading) {
        return OPENRAC_E_TOO_LATE;
    }

    // No key: all of them.
    if (key == nullptr) {
        mod->settings_locked = true;
        return OPENRAC_OK;
    }

    // A misspelt key must not pass for a lock.
    if (setting_named(*mod, key) == nullptr) {
        return OPENRAC_E_UNKNOWN;
    }

    mod->locked_settings.emplace(key);

    return OPENRAC_OK;
}

// openrac_api.on_mod_settings. Since 1.43.
int api_on_mod_settings(openrac_mod* mod, openrac_mod_setting_fn fn, void* user) {
    // Taken only during the mod's own load, with a callback.
    if (mod == nullptr || mod != g_loading || fn == nullptr) {
        return OPENRAC_E_TOO_LATE;
    }

    // One a mod: the last it gave.
    std::erase_if(g_mod_setting_callbacks, [&](const ModSettingCallback& c) {
        return c.mod == mod;
    });
    g_mod_setting_callbacks.push_back({fn, user, mod});

    return OPENRAC_OK;
}

}  // namespace openrac::mods::detail
