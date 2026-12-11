// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Script mods in Luau (mod_scripts.h, docs/port/MODS.md section 11).

#include "mod_scripts.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <memory>
#include <sstream>
#include <string_view>

#include "button_labels.h"
#include "common/c_boundary.h"
#include "common/crash.h"
#include "common/env.h"
#include "lua.h"
#include "luacode.h"
#include "lualib.h"
#include "mod_touch.h"
#include "openrac/guest.h"
#include "openrac/keys.h"
#include "openrac/openrac_mod.h"

namespace fs = std::filesystem;

namespace openrac::mods::scripts {

namespace {

constexpr std::uint32_t kRamSize = 32u * 1024u * 1024u;  // what read and write reach: game RAM

// The clock the time budget is measured on.
using Clock = std::chrono::steady_clock;

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the script mods' free functions carry no state pointer (11.4)

// The time a script may run each call, in milliseconds: OPENRAC_SCRIPT_BUDGET_MS, default 2. Read
// and written on the game's thread only.
double g_budget_ms = [] {
    const double v = env::number(env::Var::ScriptBudgetMs, 2.0);

    // A budget of zero or less would stop every script at once, so it falls back to the default.
    if (v > 0.0) {
        return v;
    }

    return 2.0;
}();

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

struct State;

// The time a script has run in the call under way: the time in the game's own code (an original
// it calls) does not count.
struct Budget {
    double used = 0.0;  // seconds, before `start`
    // When the call under way started; meaningful while `running`.
    Clock::time_point start;
    // True while a script's own code runs, false while an original it called runs.
    bool running = false;
};

// A place in a hook point's chain this mod holds.
struct Link {
    // The mod's state the link belongs to.
    State* state = nullptr;
    // The binding's hook point the link sits on.
    const openrac_script_point* point = nullptr;
    // The binding's slot for this link in the point's chain.
    openrac_script_link* link = nullptr;
    int fn = LUA_NOREF;  // the script's function
    // How the script's function runs around the original: in its place, before it, or after it.
    enum class Mode {
        Wrap,
        Before,
        After
    } mode = Mode::Wrap;
    // The call under way (calls nest: the game may reach the hook point again inside it).
    const openrac_script_value* args = nullptr;
    openrac_script_value result{};
    bool called = false;  // the original ran in this call
};

// A frame, pad or settings callback a script registered.
struct Callback {
    // The mod's state the callback belongs to.
    State* state = nullptr;
    // The registry reference of the script's function.
    int fn = LUA_NOREF;
};

// One script mod's Luau state and everything it holds: its links, callbacks and budget.
//
// Owned by g_states; used on the game's thread only.
struct State {
    // The mod as the loader handed it over.
    Mod mod;
    // The loader's functions the mod's calls go through.
    Services services;
    // The game's binding, null for a game with none.
    const openrac_script_binding* binding = nullptr;
    int disc = -1;  // the binding's index of this disc
    // The mod's own Luau state, sandboxed.
    lua_State* lua = nullptr;
    lua_State* thread = nullptr;  // the sandboxed thread every script of the mod runs in
    // The registry reference that keeps `thread` alive.
    int thread_ref = LUA_NOREF;
    // True while load() runs the mod's scripts.
    bool loading = false;
    // True once the mod has stopped; its hooks then pass to their originals.
    bool stopped = false;
    // Why the mod stopped, for load()'s result.
    std::string stop_reason;
    // The budget of the call under way.
    Budget budget;
    std::string where;  // what the call under way is: "load", "hook Hero_TurnToHeading", ...
    // The hook points' links the mod holds.
    std::vector<std::unique_ptr<Link>> links;
    // The callbacks the mod registered.
    std::vector<std::unique_ptr<Callback>> callbacks;
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the script mods' free functions carry no state pointer (11.4)

// Every script mod's state, in load order. Touched on the game's thread only.
std::vector<std::unique_ptr<State>> g_states;
const char* g_running = nullptr;  // the script mod running now, for a crash report

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Returns the mod's state a Luau state or thread belongs to, from its callbacks' userdata.
State* state_of(lua_State* lua) {
    return static_cast<State*>(lua_callbacks(lua)->userdata);
}

// Returns the seconds the budget's call has used so far, counting the run under way.
double elapsed(const Budget& b) {
    return b.used
           + (b.running ? std::chrono::duration<double>(Clock::now() - b.start).count() : 0.0);
}

// Stops the script with an error once its call runs over the budget. Luau calls it at safe points.
void interrupt(lua_State* lua, int gc) {
    // Luau also calls it for collection steps, which are not a script's time.
    if (gc >= 0) {
        return;
    }

    const State* s = state_of(lua);

    // The game's time in an original does not count, as `running` is false then.
    if (s != nullptr && s->budget.running && elapsed(s->budget) * 1000.0 > g_budget_ms) {
        luaL_error(lua, "ran over its time budget (%g ms)", g_budget_ms);
    }
}

// The message and the traceback of an error, as the handler lua_pcall calls gives them.
int traceback(lua_State* lua) {
    const char* message = lua_tostring(lua, -1);
    std::string text = message != nullptr ? message : "an error";

    text += "\n";
    text += lua_debugtrace(lua);
    lua_pushlstring(lua, text.data(), text.size());

    return 1;
}

// Writes one line to the mod's log through the loader.
void log_line(State* s, int level, const std::string& text) {
    s->services.log(s->mod.handle, level, text.c_str());
}

// The mod stops: its hooks pass straight to their originals, its callbacks no longer run.
void stop(State* s, const std::string& reason) {
    // A mod stops once; later errors add nothing.
    if (s->stopped) {
        return;
    }

    s->stopped = true;
    s->stop_reason = reason;
    log_line(s, OPENRAC_LOG_ERROR, "stopped: " + reason);

    // During load the loader learns of the stop from load()'s result, so it is not told twice.
    if (!s->loading && s->services.stopped != nullptr) {
        s->services.stopped(s->mod.handle, reason);
    }
}

// Runs the function under nargs arguments on s->thread with a fresh budget; false (and the mod
// stopped) on an error. Calls nest, each with its own budget and the outer one's put back after.
bool call(State* s, int nargs, int nresults, const std::string& where) {
    lua_State* thread = s->thread;
    const int base = lua_gettop(thread) - nargs;  // the function's index

    lua_pushcfunction(thread, traceback, "traceback");
    lua_insert(thread, base);
    const Budget saved = s->budget;
    const std::string saved_where = s->where;
    const char* saved_running = g_running;

    s->budget = Budget{0.0, Clock::now(), true};
    s->where = where;
    g_running = s->mod.id.c_str();
    const int status = lua_pcall(thread, nargs, nresults, base);

    g_running = saved_running;
    s->budget = saved;
    s->where = saved_where;
    lua_remove(thread, base);

    // An error stops the mod; the whole message goes to the log, its first line to the stop reason.
    if (status != LUA_OK) {
        const char* message = lua_tostring(thread, -1);
        std::string text = message != nullptr ? message : "an error";

        lua_pop(thread, 1);
        const std::string first = text.substr(0, text.find('\n'));

        log_line(s, OPENRAC_LOG_ERROR, std::format("script error in {}: {}", where, text));
        stop(s, std::format("{}: {}", where, first));
        return false;
    }

    return true;
}

// ---- Values ----

// Pushes a hook value as a Luau number, read as a float or an integer by `kind`.
void push_value(lua_State* lua, std::uint8_t kind, const openrac_script_value& v) {
    // A float kind holds its value in `f`; every other kind in `i`.
    if (kind == OPENRAC_SV_F32) {
        lua_pushnumber(lua, v.f);
    } else {
        lua_pushnumber(lua, static_cast<double>(v.i));
    }
}

// Returns the Luau number at `idx` as a hook value of `kind`.
openrac_script_value to_value(lua_State* lua, int idx, std::uint8_t kind) {
    openrac_script_value v{0, 0.0};
    const double n = luaL_checknumber(lua, idx);

    // A float kind keeps the number as it is.
    if (kind == OPENRAC_SV_F32) {
        v.f = n;
    } else if (kind == OPENRAC_SV_U64 && n >= 9.2e18) {
        // Past int64's range (about 9.2e18) the number goes through uint64 so a u64 keeps it.
        v.i = static_cast<std::int64_t>(static_cast<std::uint64_t>(n));  // above int64's range
    } else {
        // Every other kind is cut toward zero to an integer.
        v.i = static_cast<std::int64_t>(n);
    }

    return v;
}

// Returns the bytes one value of `kind` takes in game memory.
std::size_t kind_size(std::uint8_t kind) {
    // The sizes follow the kinds' names.
    switch (kind) {
        // One byte, signed or not.
        case OPENRAC_SV_I8:
        case OPENRAC_SV_U8:
            return 1;
        // Two bytes.
        case OPENRAC_SV_I16:
        case OPENRAC_SV_U16:
            return 2;
        // Eight bytes.
        case OPENRAC_SV_I64:
        case OPENRAC_SV_U64:
            return 8;
        // u32, i32 and f32 take four bytes.
        default:
            return 4;
    }
}

// Sets `kind` to the memory kind `name` names ("u8" ... "f32"); false for a name not listed.
bool kind_named(const char* name, std::uint8_t& kind) {
    static const std::pair<const char*, std::uint8_t> kinds[] = {
        {"u8", OPENRAC_SV_U8},
        {"i8", OPENRAC_SV_I8},
        {"u16", OPENRAC_SV_U16},
        {"i16", OPENRAC_SV_I16},
        {"u32", OPENRAC_SV_U32},
        {"i32", OPENRAC_SV_I32},
        {"f32", OPENRAC_SV_F32},
    };

    // Seven names, searched in order.
    for (const auto& [n, k] : kinds) {
        // The name matches this kind.
        if (std::strcmp(n, name) == 0) {
            kind = k;
            return true;
        }
    }

    return false;
}

// Raises a Luau error when `size` bytes at `address` would run past game RAM.
void check_address(lua_State* lua, std::uint64_t address, std::size_t size) {
    // Scripts may read and write game RAM only, never past its end.
    if (address + size > kRamSize) {
        luaL_error(
            lua, "address 0x%llx is outside game RAM", static_cast<unsigned long long>(address)
        );
    }
}

// Pushes the value of `kind` at game address `address`, raising an error past game RAM.
void push_memory(lua_State* lua, std::uint8_t kind, std::uint32_t address) {
    check_address(lua, address, kind_size(kind));
    const std::uint8_t* p = openrac_guest_base + address;

    // Each kind is read at its own width and sign, little-endian as the console stores it.
    switch (kind) {
        // Unsigned 8 bits.
        case OPENRAC_SV_U8:
            lua_pushnumber(lua, *p);
            break;
        // Signed 8 bits.
        case OPENRAC_SV_I8:
            lua_pushnumber(lua, static_cast<std::int8_t>(*p));
            break;
        // Unsigned 16 bits.
        case OPENRAC_SV_U16: {
            std::uint16_t v = 0;
            std::memcpy(&v, p, 2);
            lua_pushnumber(lua, v);
            break;
        }
        // Signed 16 bits.
        case OPENRAC_SV_I16: {
            std::int16_t v = 0;
            std::memcpy(&v, p, 2);
            lua_pushnumber(lua, v);
            break;
        }
        // Unsigned 32 bits.
        case OPENRAC_SV_U32: {
            std::uint32_t v = 0;
            std::memcpy(&v, p, 4);
            lua_pushnumber(lua, v);
            break;
        }
        // Signed 32 bits.
        case OPENRAC_SV_I32: {
            std::int32_t v = 0;
            std::memcpy(&v, p, 4);
            lua_pushnumber(lua, v);
            break;
        }
        // f32 and any other kind read as a 32-bit float.
        default: {
            float v = 0.0f;
            std::memcpy(&v, p, 4);
            lua_pushnumber(lua, v);
            break;
        }
    }
}

// Writes `value` as `kind` at game address `address`, raising an error past game RAM.
void write_memory(lua_State* lua, std::uint8_t kind, std::uint32_t address, double value) {
    check_address(lua, address, kind_size(kind));
    std::uint8_t* p = openrac_guest_base + address;

    // A float is stored as its bits; the integer path would cut it to a whole number.
    if (kind == OPENRAC_SV_F32) {
        const float v = static_cast<float>(value);

        std::memcpy(p, &v, 4);
        return;
    }

    const auto n = static_cast<std::int64_t>(value);
    const auto u = static_cast<std::uint32_t>(n);

    std::memcpy(
        p, &u, kind_size(kind)
    );  // little-endian, as the console and every host of the port
}

// ---- openrac.fields and openrac.pvars ----

// A node of the fields' tree: a leaf is one field, the rest tables of them.
struct FieldNode {
    // The node's children by name; empty for a leaf.
    std::map<std::string, std::unique_ptr<FieldNode>> children;
    // The field a leaf stands for; null for a table.
    const openrac_script_field* field = nullptr;
};

// The binding's fields as a tree of dotted names, built once per binding.
struct FieldTree {
    // The tree's unnamed top, which `openrac.fields` shows.
    FieldNode root;
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the script mods' free functions carry no state pointer (11.4)

// Each binding's field tree, made when its first script mod loads. Game thread only.
std::map<const openrac_script_binding*, std::unique_ptr<FieldTree>> g_trees;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Puts `f` in `tree`: its dotted path becomes a chain of nodes ending in its leaf.
void add_field(FieldTree& tree, const openrac_script_field& f) {
    FieldNode* node = &tree.root;
    std::string_view path = f.path;

    // Walks the path one name at a time, making the nodes it lacks.
    while (!path.empty()) {
        const std::size_t dot = path.find('.');
        auto& child = node->children[std::string(path.substr(0, dot))];

        // The first field under this name makes its node.
        if (!child) {
            child = std::make_unique<FieldNode>();
        }

        node = child.get();
        // The last name has no dot after it, which ends the walk.
        path = dot == std::string_view::npos ? std::string_view() : path.substr(dot + 1);
    }

    node->field = &f;
}

// Returns the top of `b`'s field tree, building the tree on first use.
FieldNode* tree_of(const openrac_script_binding* b) {
    auto& t = g_trees[b];

    // The tree is built once per binding and kept for every mod after.
    if (!t) {
        t = std::make_unique<FieldTree>();

        // Each field of the binding goes in the tree.
        for (int i = 0; i < b->field_count; ++i) {
            add_field(*t, b->fields[i]);
        }
    }

    return &t->root;
}

// Pushes a userdata for `node` with the `openrac.fields` metatable, so its fields read by name.
void push_node(lua_State* lua, FieldNode* node) {
    *static_cast<FieldNode**>(lua_newuserdata(lua, sizeof(FieldNode*))) = node;
    luaL_getmetatable(lua, "openrac.fields");
    lua_setmetatable(lua, -2);
}

// Returns the field's address on this disc, raising a Luau error when the disc has none.
std::uint32_t field_address(lua_State* lua, State* s, const openrac_script_field* f) {
    // A disc the binding does not know has no addresses.
    const std::uint32_t a = s->disc >= 0 ? f->addresses[s->disc] : 0;

    // Address 0 marks a field this disc does not have.
    if (a == 0) {
        luaL_error(lua, "field %s is not on this disc", f->path);
    }

    return a;
}

// Reads `openrac.fields.<key>`: a leaf's value from game memory, or the node of a table.
int fields_index(lua_State* lua) {
    FieldNode* node = *static_cast<FieldNode**>(luaL_checkudata(lua, 1, "openrac.fields"));
    const char* key = luaL_checkstring(lua, 2);
    const auto it = node->children.find(key);

    // A name the binding does not have is a script's mistake, so it raises an error.
    if (it == node->children.end()) {
        luaL_error(lua, "no field %s", key);
    }

    FieldNode* child = it->second.get();

    // A leaf reads its value from game memory; a table reads as another node.
    if (child->field != nullptr) {
        push_memory(lua, child->field->kind, field_address(lua, state_of(lua), child->field));
    } else {
        push_node(lua, child);
    }

    return 1;
}

// Writes a leaf field of `openrac.fields` into game memory.
int fields_newindex(lua_State* lua) {
    FieldNode* node = *static_cast<FieldNode**>(luaL_checkudata(lua, 1, "openrac.fields"));
    const char* key = luaL_checkstring(lua, 2);
    const auto it = node->children.find(key);

    // Only a leaf can be set; a table or an unknown name is an error.
    if (it == node->children.end() || it->second->field == nullptr) {
        luaL_error(lua, "no field %s to set", key);
    }

    const openrac_script_field* f = it->second->field;

    // The binding marks the fields a script may only read.
    if (f->readonly) {
        luaL_error(lua, "field %s is read-only", f->path);
    }

    write_memory(lua, f->kind, field_address(lua, state_of(lua), f), luaL_checknumber(lua, 3));

    return 0;
}

// A moby's pvars as `openrac.pvars` shows them: its class's list and where its pvars sit.
struct Pvars {
    // The class's entry in the binding's catalogue.
    const openrac_script_class* cls;
    // The game address of the moby's pvars.
    std::uint32_t base;
};

// Returns the pvar `key` of the class, raising a Luau error when the class has none.
const openrac_script_pvar* pvar_named(lua_State* lua, Pvars* p, const char* key) {
    // The binding lists a class's pvars in an array, searched by name.
    for (int i = 0; i < p->cls->pvar_count; ++i) {
        // The name matches this pvar.
        if (std::strcmp(p->cls->pvars[i].name, key) == 0) {
            return &p->cls->pvars[i];
        }
    }

    luaL_error(lua, "a %s has no pvar %s", p->cls->name, key);

    return nullptr;
}

// Reads a pvar by name, or the class's name for the key "class".
int pvars_index(lua_State* lua) {
    auto* p = static_cast<Pvars*>(luaL_checkudata(lua, 1, "openrac.pvars"));
    const char* key = luaL_checkstring(lua, 2);

    // "class" names the moby's class rather than a pvar.
    if (std::strcmp(key, "class") == 0) {
        lua_pushstring(lua, p->cls->name);
        return 1;
    }

    const openrac_script_pvar* v = pvar_named(lua, p, key);

    push_memory(lua, v->kind, p->base + v->offset);

    return 1;
}

// Writes a pvar by name into game memory.
int pvars_newindex(lua_State* lua) {
    auto* p = static_cast<Pvars*>(luaL_checkudata(lua, 1, "openrac.pvars"));
    const openrac_script_pvar* v = pvar_named(lua, p, luaL_checkstring(lua, 2));

    // The binding marks the pvars a script may only read.
    if (v->readonly) {
        luaL_error(lua, "pvar %s of a %s is read-only", v->name, p->cls->name);
    }

    write_memory(lua, v->kind, p->base + v->offset, luaL_checknumber(lua, 3));

    return 0;
}

// openrac.pvars(moby): its class's pvars by name, or nil (a class the catalogue does not have).
int api_pvars(lua_State* lua) {
    const State* s = state_of(lua);
    const openrac_script_moby* m = s->binding->moby;
    const auto moby = static_cast<std::uint32_t>(luaL_checknumber(lua, 1));

    // A binding with no moby layout, or a null moby, has no pvars.
    if (m == nullptr || moby == 0) {
        lua_pushnil(lua);
        return 1;
    }

    // The record must reach past the class field and the 4-byte pvars pointer.
    check_address(lua, moby, std::max(m->class_offset, m->pvars_offset) + 4u);
    push_memory(lua, m->class_kind, moby + m->class_offset);
    const auto number = static_cast<std::int32_t>(lua_tonumber(lua, -1));

    lua_pop(lua, 1);

    // The class number picks the catalogue entry; a class not listed gives nil.
    for (int i = 0; i < m->class_count; ++i) {
        // The moby's class is this entry: its pvars are read through the moby's pvars pointer.
        if (m->classes[i].number == number) {
            std::uint32_t base = 0;

            std::memcpy(&base, openrac_guest_base + moby + m->pvars_offset, 4);
            auto* p = static_cast<Pvars*>(lua_newuserdata(lua, sizeof(Pvars)));

            *p = {&m->classes[i], base};
            luaL_getmetatable(lua, "openrac.pvars");
            lua_setmetatable(lua, -2);
            return 1;
        }
    }

    lua_pushnil(lua);

    return 1;
}

// ---- The hook points ----

// Runs the hooked function's original from a script: with the call's own arguments when given
// none, else with the ones given. Its link is the C closure's upvalue.
int call_original(lua_State* lua) {
    auto* l = static_cast<Link*>(lua_tolightuserdata(lua, lua_upvalueindex(1)));

    // Outside the hook's call there are no arguments to pass on.
    if (l == nullptr || l->args == nullptr) {
        luaL_error(lua, "original() is for the hook's call only");
    }

    const openrac_script_point* p = l->point;
    // At least one slot, so `args.data()` points somewhere for a point with no arguments.
    std::vector<openrac_script_value> args(static_cast<std::size_t>(std::max(1, p->arg_count)));

    // original() with no arguments passes the call's own.
    if (lua_gettop(lua) == 0) {
        std::copy(l->args, l->args + p->arg_count, args.begin());  // original(): the call's own
    } else {
        // Otherwise each argument is read as its point's kind.
        for (int i = 0; i < p->arg_count; ++i) {
            args[static_cast<std::size_t>(i)] = to_value(lua, i + 1, p->arg_kinds[i]);
        }
    }

    State* s = l->state;
    // The game's own time is not the script's.
    Budget& b = s->budget;

    b.used = elapsed(b);
    b.running = false;
    const char* saved_running = g_running;

    g_running = nullptr;
    openrac_script_value r{0, 0.0};

    p->call(l->link->original, args.data(), &r);
    g_running = saved_running;
    b.start = Clock::now();
    b.running = true;
    l->called = true;
    l->result = r;

    // A void original gives the script nothing back.
    if (p->result_kind == OPENRAC_SV_VOID) {
        return 0;
    }

    push_value(lua, p->result_kind, r);

    return 1;
}

// Returns the binding's hook point `name` names (by its id or any alias), raising a Luau error
// when the binding has none.
const openrac_script_point* find_point(lua_State* lua, const State* s, const char* name) {
    const openrac_script_point* point = nullptr;
    // By its id or any alias: the binding's points are named by their ids.
    const char* id = openrac_script_hook_id(s->binding, name);

    // Find the point whose id the name or alias resolved to.
    for (int i = 0; i < s->binding->point_count; ++i) {
        // Ids are unique, so at most one point matches.
        if (std::strcmp(s->binding->points[i].name, id) == 0) {
            point = &s->binding->points[i];
        }
    }

    // A name the game's binding lacks is a script's mistake.
    if (point == nullptr) {
        luaL_error(lua, "there is no hook point %s for %s", name, s->binding->game);
    }

    return point;
}

// Returns the first free chain slot of `point`, raising a Luau error when every one is taken.
int free_slot(lua_State* lua, const openrac_script_point* point, const char* name) {
    int free_link = -1;

    // Each point has a fixed number of chain slots; take the first one free.
    for (int k = 0; k < OPENRAC_SCRIPT_LINKS; ++k) {
        // A slot with no runtime link is free.
        if (point->links[k].runtime == nullptr) {
            free_link = k;
            break;
        }
    }

    // Every slot is taken by other script mods.
    if (free_link < 0) {
        luaL_error(
            lua, "hook point %s already has %d script mods on it", name, OPENRAC_SCRIPT_LINKS
        );
    }

    return free_link;
}

// Takes a place in the chain of hook point `name` with the script's function, run as `mode` says.
int take_hook(lua_State* lua, Link::Mode mode) {
    State* s = state_of(lua);
    const char* name = luaL_checkstring(lua, 1);

    luaL_checktype(lua, 2, LUA_TFUNCTION);

    // A mod takes its hooks while its scripts first run, as a native mod does in openrac_mod_load.
    if (!s->loading) {
        luaL_error(lua, "hooks are taken while the mod's scripts first run");
    }

    const openrac_script_point* point = find_point(lua, s, name);
    const int free_link = free_slot(lua, point, name);

    auto link = std::make_unique<Link>();

    link->state = s;
    link->point = point;
    link->link = &point->links[free_link];
    link->mode = mode;
    lua_pushvalue(lua, 2);
    link->fn = lua_ref(lua, -1);
    lua_pop(lua, 1);
    void* original = nullptr;

    const int result = s->services.hook(
        s->mod.handle, point->name, point->signature, point->thunks[free_link], &original
    );

    // The loader refused the hook; the script's reference is dropped before the error.
    if (result != OPENRAC_HOOK_OK) {
        lua_unref(lua, link->fn);
        luaL_error(lua, "hook point %s refused (%d)", name, result);
    }

    link->link->original = original;
    link->link->runtime = link.get();
    s->links.push_back(std::move(link));

    return 0;
}

// openrac.hook(name, fn): fn runs in the original's place and may call original().
int api_hook(lua_State* lua) {
    return take_hook(lua, Link::Mode::Wrap);
}

// openrac.before(name, fn): fn runs before the original.
int api_before(lua_State* lua) {
    return take_hook(lua, Link::Mode::Before);
}

// openrac.after(name, fn): fn runs after the original.
int api_after(lua_State* lua) {
    return take_hook(lua, Link::Mode::After);
}

// ---- Callbacks ----

// Runs a script's on_frame function once a frame; the loader calls it on the game's thread.
void frame_callback(void* user) {
    auto* c = static_cast<Callback*>(user);
    State* s = c->state;

    // A stopped mod's callbacks no longer run.
    if (s->stopped) {
        return;
    }

    lua_getref(s->thread, c->fn);
    call(s, 0, 0, "on_frame");
}

// Runs a script's on_pad function on the pad report of `port`, then copies its changes back.
void pad_callback(void* user, int port, std::uint8_t* report, int size) {
    auto* c = static_cast<Callback*>(user);
    State* s = c->state;

    // A stopped mod's callbacks no longer run, and an empty report has nothing to pass.
    if (s->stopped || size <= 0) {
        return;
    }

    lua_State* thread = s->thread;

    lua_getref(thread, c->fn);
    lua_pushnumber(thread, port);
    void* buffer = lua_newbuffer(thread, static_cast<std::size_t>(size));

    std::memcpy(buffer, report, static_cast<std::size_t>(size));
    lua_pushvalue(thread, -1);
    const int ref = lua_ref(thread, -1);  // kept to read back after the call

    lua_pop(thread, 1);

    // An error stops the mod and leaves the report as it was.
    if (call(s, 2, 0, "on_pad")) {
        lua_getref(thread, ref);
        std::size_t len = 0;

        // Only a buffer of the report's own size is copied back, so the report keeps its length.
        if (const void* after = lua_tobuffer(thread, -1, &len);
            after != nullptr && len == static_cast<std::size_t>(size)) {
            std::memcpy(report, after, len);
        }

        lua_pop(thread, 1);
    }

    lua_unref(thread, ref);
}

// The mod's settings changed in the launcher's list (interface 1.15): the script's copy read again
// from the loader's, then its function.
void settings_callback(void* user) {
    auto* c = static_cast<Callback*>(user);
    State* s = c->state;

    // A stopped mod's callbacks no longer run.
    if (s->stopped) {
        return;
    }

    // A loader without settings_of leaves the script's copy as it was.
    if (s->services.settings_of != nullptr) {
        // A loader that has no settings for the mod leaves the copy too.
        if (const auto* now = s->services.settings_of(s->mod.handle); now != nullptr) {
            s->mod.settings = *now;
        }
    }

    lua_getref(s->thread, c->fn);
    call(s, 0, 0, "on_settings");
}

// Registers the script's function at 1 as an on_pad callback when `pad`, else as on_frame.
int add_callback(lua_State* lua, bool pad) {
    State* s = state_of(lua);

    luaL_checktype(lua, 1, LUA_TFUNCTION);

    // Callbacks are set during load only, as hooks are.
    if (!s->loading) {
        luaL_error(lua, "callbacks are set while the mod's scripts first run");
    }

    auto c = std::make_unique<Callback>();

    c->state = s;
    lua_pushvalue(lua, 1);
    c->fn = lua_ref(lua, -1);
    lua_pop(lua, 1);
    // `pad` picks the pad callback; otherwise it is a frame callback.
    const int result = pad ? s->services.on_pad(s->mod.handle, pad_callback, c.get())
                           : s->services.on_frame(s->mod.handle, frame_callback, c.get());

    // The loader refused it; the script's error says why.
    if (result != OPENRAC_HOOK_OK) {
        luaL_error(lua, "the callback was refused (%d)", result);
    }

    s->callbacks.push_back(std::move(c));

    return 0;
}

// openrac.on_frame(fn): fn once a frame.
int api_on_frame(lua_State* lua) {
    return add_callback(lua, false);
}

// openrac.on_settings(fn) (interface 1.15): fn after the launcher changed the mod's settings.
int api_on_settings(lua_State* lua) {
    State* s = state_of(lua);

    luaL_checktype(lua, 1, LUA_TFUNCTION);

    // Callbacks are set during load only, as hooks are.
    if (!s->loading) {
        luaL_error(lua, "callbacks are set while the mod's scripts first run");
    }

    // A loader without on_settings cannot tell the script of changes.
    if (s->services.on_settings == nullptr) {
        luaL_error(lua, "this OpenRAC cannot tell a mod of its settings' changes");
    }

    auto c = std::make_unique<Callback>();

    c->state = s;
    lua_pushvalue(lua, 1);
    c->fn = lua_ref(lua, -1);
    lua_pop(lua, 1);

    // The loader refused it; the script's error says why.
    if (const int result = s->services.on_settings(s->mod.handle, settings_callback, c.get());
        result != OPENRAC_HOOK_OK) {
        luaL_error(lua, "the callback was refused (%d)", result);
    }

    s->callbacks.push_back(std::move(c));

    return 0;
}

// openrac.on_pad(fn): fn(port, report) on each pad report, which it may change.
int api_on_pad(lua_State* lua) {
    return add_callback(lua, true);
}

// ---- The rest of openrac ----

// Returns the Luau arguments as text joined by spaces, as print() shows them.
std::string joined(lua_State* lua) {
    std::string out;

    // Each argument is turned to text and joined with one space between.
    for (int i = 1; i <= lua_gettop(lua); ++i) {
        std::size_t len = 0;
        const char* s = luaL_tolstring(lua, i, &len);

        out += (i == 1 ? "" : " ") + std::string(s, len);
        lua_pop(lua, 1);
    }

    return out;
}

// openrac.log(...): its arguments joined by spaces, as one info line of the mod's log.
int api_log(lua_State* lua) {
    log_line(state_of(lua), OPENRAC_LOG_INFO, joined(lua));
    return 0;
}

// openrac.warn(...): its arguments joined by spaces, as one warning line of the mod's log.
int api_warn(lua_State* lua) {
    log_line(state_of(lua), OPENRAC_LOG_WARN, joined(lua));
    return 0;
}

// openrac.setting(key): the setting's value as its manifest type, or nil for a key not declared.
int api_setting(lua_State* lua) {
    State* s = state_of(lua);
    const auto it = s->mod.settings.find(luaL_checkstring(lua, 1));

    // A key the manifest does not declare reads as nil.
    if (it == s->mod.settings.end()) {
        lua_pushnil(lua);
        return 1;
    }

    const SettingValue& v = it->second;

    // Each setting reads as the Luau type of its manifest type.
    switch (v.type) {
        // A boolean.
        case SettingType::Bool:
            lua_pushboolean(lua, v.b);
            break;
        // An integer, as a Luau number.
        case SettingType::Int:
            lua_pushnumber(lua, static_cast<double>(v.i));
            break;
        // A float, as a Luau number.
        case SettingType::Float:
            lua_pushnumber(lua, v.f);
            break;
        // Any other type is a string.
        case SettingType::Choice:
        case SettingType::String:
        case SettingType::Keybind:
        default:
            lua_pushlstring(lua, v.s.data(), v.s.size());
            break;
    }

    return 1;
}

// Sets setting `key`, of manifest type `type`, to the value at argument 2 through the loader's
// 1.15 setters; the loader's result, or OPENRAC_HOOK_UNKNOWN for a value not of the setting's type.
int set_value(lua_State* lua, const State* s, const char* key, SettingType type) {
    int result = OPENRAC_HOOK_UNKNOWN;

    // The value must be of the setting's type, else the call reports false.
    switch (type) {
        // A boolean setting takes a boolean.
        case SettingType::Bool:
            // A value of another type is refused.
            if (lua_isboolean(lua, 2)) {
                result = s->services.setting_set_bool(s->mod.handle, key, lua_toboolean(lua, 2));
            }

            break;
        // An integer setting takes a whole number.
        case SettingType::Int:
            // A value of another type is refused.
            if (lua_type(lua, 2) == LUA_TNUMBER) {
                const double n = lua_tonumber(lua, 2);

                // Below 2^53 (about 9.007e15) a double holds every whole number exactly.
                if (std::floor(n) == n && std::fabs(n) < 9.0e15) {
                    result = s->services
                                 .setting_set_int(s->mod.handle, key, static_cast<std::int64_t>(n));
                }
            }

            break;
        // A float setting takes any number.
        case SettingType::Float:
            // A value of another type is refused.
            if (lua_type(lua, 2) == LUA_TNUMBER) {
                result = s->services.setting_set_float(s->mod.handle, key, lua_tonumber(lua, 2));
            }

            break;
        // A string setting takes a string.
        case SettingType::Choice:
        case SettingType::String:
        case SettingType::Keybind:
        default:
            // A value of another type is refused.
            if (lua_type(lua, 2) == LUA_TSTRING) {
                result = s->services.setting_set_string(s->mod.handle, key, lua_tostring(lua, 2));
            }

            break;
    }

    return result;
}

// openrac.set_setting(key, value) (interface 1.15): the setting set for this run and in the
// launcher's list, by its type in the manifest; true when it is one the mod declares and the value
// one it takes.
int api_set_setting(lua_State* lua) {
    State* s = state_of(lua);
    const char* key = luaL_checkstring(lua, 1);

    luaL_checkany(lua, 2);
    const auto it = s->mod.settings.find(key);
    int result = OPENRAC_HOOK_UNKNOWN;

    // A key the mod declares, with a loader that has the 1.15 setters (all four come together).
    if (it != s->mod.settings.end() && s->services.setting_set_bool != nullptr) {
        result = set_value(lua, s, key, it->second.type);
    }

    // A set value is read back, so setting() shows what the loader kept.
    if (result == OPENRAC_HOOK_OK && s->services.settings_of != nullptr) {
        // A loader that has no settings for the mod leaves the copy as it was.
        if (const auto* now = s->services.settings_of(s->mod.handle); now != nullptr) {
            s->mod.settings = *now;
        }
    }

    lua_pushboolean(lua, result == OPENRAC_HOOK_OK);

    return 1;
}

// ---- The keyboard and mouse (interface 1.2) ----

// Returns the window's keyboard and mouse state, or null with a loader that has none.
const openrac_input* input_of(lua_State* lua) {
    const State* s = state_of(lua);

    // A loader older than interface 1.2 has no input to give.
    return s->services.input != nullptr ? s->services.input() : nullptr;
}

// Returns the bind the name at argument 1 names, raising a Luau error for an unknown name.
int bind_named(lua_State* lua) {
    std::size_t len = 0;
    const char* name = luaL_checklstring(lua, 1, &len);
    const int bind = openrac_bind_from_name_n(name, len);

    // An unknown name is the script's mistake.
    if (bind == OPENRAC_BIND_NONE) {
        luaL_error(lua, "no key, mouse button or wheel direction is named \"%s\"", name);
    }

    return bind;
}

// openrac.key(name): true while the key, mouse button or wheel direction is held.
int api_key(lua_State* lua) {
    const int bind = bind_named(lua);

    lua_pushboolean(lua, openrac_bind_held(input_of(lua), bind));
    return 1;
}

// openrac.pressed(name): true on the frame the key, mouse button or wheel direction goes down.
int api_pressed(lua_State* lua) {
    const int bind = bind_named(lua);

    lua_pushboolean(lua, openrac_bind_pressed(input_of(lua), bind));
    return 1;
}

// openrac.mouse(): the mouse's and wheel's moves this frame, x then y; 0 with no input.
int api_mouse(lua_State* lua) {
    const openrac_input* in = input_of(lua);

    // Each value is 0 with no input.
    lua_pushnumber(lua, in != nullptr ? in->mouse_dx : 0.0);
    lua_pushnumber(lua, in != nullptr ? in->mouse_dy : 0.0);
    lua_pushnumber(lua, in != nullptr ? in->wheel_x : 0.0);
    lua_pushnumber(lua, in != nullptr ? in->wheel_y : 0.0);

    return 4;
}

// openrac.window(): whether the window has focus, the mouse is captured, the overlay is open.
int api_window(lua_State* lua) {
    const openrac_input* in = input_of(lua);

    lua_pushboolean(lua, in != nullptr && in->focused != 0);
    lua_pushboolean(lua, in != nullptr && in->captured != 0);
    lua_pushboolean(lua, in != nullptr && in->overlay != 0);

    return 3;
}

// openrac.pointer(): the pointer's place and whether it is inside; 0 and false with no input.
int api_pointer(lua_State* lua) {
    const openrac_input* in = input_of(lua);
    // An input struct from before the pointer fields is too small to hold them.
    const bool has = in != nullptr && in->size >= offsetof(openrac_input, reserved2);

    // Each value is 0 or false without the pointer fields.
    lua_pushnumber(lua, has ? in->pointer_x : 0.0);
    lua_pushnumber(lua, has ? in->pointer_y : 0.0);
    lua_pushboolean(lua, has && in->pointer_inside != 0);

    return 3;
}

// Interface 1.37: drives pad `port`'s motors as the game's vibration does (openrac_api.set_motors):
// `small_motor` a boolean, `large_motor` 0 to 255. True when the port took it.
int api_set_motors(lua_State* lua) {
    const State* s = state_of(lua);
    const double port = luaL_checknumber(lua, 1);

    luaL_checktype(lua, 2, LUA_TBOOLEAN);
    const double large = luaL_checknumber(lua, 3);
    const bool whole = std::floor(port) == port && std::floor(large) == large;

    // Only whole numbers in range reach the loader, and only one that has set_motors.
    const bool ok = whole && port >= 0 && port <= 1 && large >= 0 && large <= 255
                    && s->services.set_motors != nullptr
                    && s->services.set_motors(
                           s->mod.handle,
                           static_cast<int>(port),
                           lua_toboolean(lua, 2) ? 1 : 0,
                           static_cast<int>(large)
                       ) == OPENRAC_HOOK_OK;
    lua_pushboolean(lua, ok ? 1 : 0);

    return 1;
}

// Interface 1.37: greys an option of the port's menu out or makes it usable, by its name
// (openrac_api.menu_option_set): "on", "off" or "default". True when the port took it.
int api_menu_option_set(lua_State* lua) {
    const State* s = state_of(lua);
    const char* option = luaL_checkstring(lua, 1);
    const std::string_view state = luaL_checkstring(lua, 2);
    int value = OPENRAC_MENU_OPTION_DEFAULT;

    // "on" and "off" set the option; "default" leaves the value; any other word is an error.
    if (state == "on") {
        value = OPENRAC_MENU_OPTION_ON;
    } else if (state == "off") {
        value = OPENRAC_MENU_OPTION_OFF;
    } else if (state != "default") {
        luaL_argerror(lua, 2, "\"on\", \"off\" or \"default\"");
    }

    // A loader without menu_option_set takes nothing.
    const bool ok = s->services.menu_option_set != nullptr
                    && s->services.menu_option_set(s->mod.handle, option, value) == OPENRAC_HOOK_OK;
    lua_pushboolean(lua, ok ? 1 : 0);

    return 1;
}

// Interface 1.42: the version of the mod `id` when it is loaded, else nil. During the scripts'
// first run only the mods loaded before this one are; from the first on_frame every mod that loaded
// is.
int api_mod_loaded(lua_State* lua) {
    const State* s = state_of(lua);
    const char* id = luaL_checkstring(lua, 1);

    // A loader without mod_version knows no other mods.
    const char* version =
        s->services.mod_version != nullptr ? s->services.mod_version(id) : nullptr;

    // A mod not loaded, or a loader without mod_version, gives nil.
    if (version != nullptr) {
        lua_pushstring(lua, version);
    } else {
        lua_pushnil(lua);
    }

    return 1;
}

// Returns the name of label kind `kind` as the script sees it; "playstation" for the PlayStation's
// own symbols.
const char* kind_name(int kind) {
    // Keyboard keys.
    if (kind == OPENRAC_BUTTONS_KEYS) {
        return "keys";
    }

    // A pad's lettered buttons.
    if (kind == OPENRAC_BUTTONS_LETTERS) {
        return "letters";
    }

    return "playstation";
}

// Interface 1.31: the label of the pad's button `button` (an OPENRAC_PAD_* bit) for the player's
// device now, and its kind: "playstation", "letters" or "keys"; nil, nil for no single button.
int api_button_label(lua_State* lua) {
    const auto button = static_cast<std::uint32_t>(luaL_checknumber(lua, 1));
    char out[32];
    const int kind = button_labels::label_into(button, out, sizeof out);

    // A bit that is not one single button has no label.
    if (kind < 0) {
        lua_pushnil(lua);
        lua_pushnil(lua);
        return 2;
    }

    lua_pushstring(lua, out);
    lua_pushstring(lua, kind_name(kind));

    return 2;
}

// openrac.take_input(device, ...): takes "keyboard" and "mouse" input from the game for the mod.
int api_take_input(lua_State* lua) {
    const State* s = state_of(lua);

    // A mod takes input during load only, as it takes its hooks.
    if (!s->loading) {
        luaL_error(lua, "take_input is called while the mod's scripts first run");
    }

    uint32_t devices = 0;

    // Each argument names one device to take.
    for (int i = 1; i <= lua_gettop(lua); ++i) {
        const std::string_view d = luaL_checkstring(lua, i);

        // "keyboard" and "mouse" are the only devices; any other name is an error.
        if (d == "keyboard") {
            devices |= OPENRAC_INPUT_KEYBOARD;
        } else if (d == "mouse") {
            devices |= OPENRAC_INPUT_MOUSE;
        } else {
            luaL_error(lua, "take_input: \"keyboard\" or \"mouse\"");
        }
    }

    // A loader older than interface 1.2, or one that refuses, fails the script.
    if (s->services.take_input == nullptr
        || s->services.take_input(s->mod.handle, devices) != OPENRAC_HOOK_OK) {
        luaL_error(lua, "take_input was refused");
    }

    return 0;
}

// openrac.capture_mouse(on): captures the mouse for the mod, or lets it go.
int api_capture_mouse(lua_State* lua) {
    const State* s = state_of(lua);

    // A loader older than interface 1.2 cannot capture the mouse, so the call does nothing.
    if (s->services.capture_mouse != nullptr) {
        s->services.capture_mouse(s->mod.handle, lua_toboolean(lua, 1) ? 1 : 0);
    }

    return 0;
}

// ---- The on-screen pad's buttons (interface 1.13) ----

// openrac.touch_define(json): the mod's sets of on-screen buttons; false with a warning when bad.
int api_touch_define(lua_State* lua) {
    State* s = state_of(lua);
    std::string error;
    const bool ok = touch::define(s->mod.id, luaL_checkstring(lua, 1), error);

    // The reason a set is refused goes to the mod's log.
    if (!ok) {
        log_line(s, OPENRAC_LOG_WARN, error);
    }

    lua_pushboolean(lua, ok ? 1 : 0);

    return 1;
}

// openrac.touch_icon(name, svg): an icon for the mod's on-screen buttons; false with a warning.
int api_touch_icon(lua_State* lua) {
    State* s = state_of(lua);
    std::string error;

    const bool ok =
        touch::icon(s->mod.id, luaL_checkstring(lua, 1), luaL_checkstring(lua, 2), error);

    // The reason an icon is refused goes to the mod's log.
    if (!ok) {
        log_line(s, OPENRAC_LOG_WARN, error);
    }

    lua_pushboolean(lua, ok ? 1 : 0);

    return 1;
}

// openrac.touch_push(context): shows the mod's buttons of that context; "" gives it back.
int api_touch_push(lua_State* lua) {
    touch::push(state_of(lua)->mod.id, luaL_optstring(lua, 1, ""));
    return 0;
}

// openrac.touch_hint(text, on): shows the hint text, or takes it down.
int api_touch_hint(lua_State* lua) {
    touch::hint(state_of(lua)->mod.id, luaL_checkstring(lua, 1), lua_toboolean(lua, 2) != 0);
    return 0;
}

// openrac.read(type, address): the value of the type at a game RAM address.
int api_read(lua_State* lua) {
    std::uint8_t kind = 0;

    // A type name that is not listed is the script's mistake.
    if (!kind_named(luaL_checkstring(lua, 1), kind)) {
        luaL_error(lua, "read: the type is one of u8 i8 u16 i16 u32 i32 f32");
    }

    const double a = luaL_checknumber(lua, 2);

    // Addresses past game RAM are refused before the cast to 32 bits.
    if (a < 0 || a >= kRamSize) {
        luaL_error(lua, "read: address %f is outside game RAM", a);
    }

    push_memory(lua, kind, static_cast<std::uint32_t>(a));

    return 1;
}

// openrac.write(type, address, value): writes the value as the type at a game RAM address.
int api_write(lua_State* lua) {
    std::uint8_t kind = 0;

    // A type name that is not listed is the script's mistake.
    if (!kind_named(luaL_checkstring(lua, 1), kind)) {
        luaL_error(lua, "write: the type is one of u8 i8 u16 i16 u32 i32 f32");
    }

    const double a = luaL_checknumber(lua, 2);

    // Addresses past game RAM are refused before the cast to 32 bits.
    if (a < 0 || a >= kRamSize) {
        luaL_error(lua, "write: address %f is outside game RAM", a);
    }

    write_memory(lua, kind, static_cast<std::uint32_t>(a), luaL_checknumber(lua, 3));

    return 0;
}

// Reads the whole file at `path` into `out`; false when it cannot be opened.
bool read_file(const fs::path& path, std::string& out) {
    const std::ifstream f(path, std::ios::binary);

    // A missing or unreadable file.
    if (!f) {
        return false;
    }

    std::ostringstream s;

    s << f.rdbuf();
    out = s.str();

    return true;
}

// Compiles and loads one of the mod's files onto `thread`'s stack as a function; false and the
// message there.
bool load_chunk(State* s, lua_State* thread, const std::string& rel) {
    std::string source;

    // A missing or unreadable file leaves its message on the stack, as a failed compile does.
    if (!read_file(s->mod.folder / fs::path(rel), source)) {
        lua_pushstring(thread, std::format("{} cannot be read", rel).c_str());
        return false;
    }

    std::size_t size = 0;

    // luau_compile's buffer comes from malloc; it is freed once luau_load has read it.
    const std::unique_ptr<char, decltype(&std::free)> bytecode(
        luau_compile(source.data(), source.size(), nullptr, &size), &std::free
    );
    const std::string chunk = "=" + s->mod.id + "/" + rel;
    const int status = luau_load(thread, chunk.c_str(), bytecode.get(), size, 0);

    return status == 0;
}

// require(name): another .luau file of the mod's own folder ("util", "lib/util"), run once.
int api_require(lua_State* lua) {
    State* s = state_of(lua);
    std::string name = luaL_checkstring(lua, 1);

    // A name may leave out the .luau ending.
    if (!name.ends_with(".luau")) {
        name += ".luau";
    }

    // Only a file inside the mod's own folder may be required.
    if (!script_path(name)) {
        luaL_error(lua, "require: %s is not a file of the mod's own folder", name.c_str());
    }

    // Each file runs once; later requires get the value its first run returned.
    lua_getfield(lua, LUA_REGISTRYINDEX, "openrac.modules");
    lua_getfield(lua, -1, name.c_str());

    // The file has run before; give back its value.
    if (!lua_isnil(lua, -1)) {
        return 1;
    }

    lua_pop(lua, 1);

    // A file that does not compile raises its message as the error.
    if (!load_chunk(s, lua, name)) {
        lua_error(lua);
    }

    lua_call(lua, 0, 1);

    // A file that returns nothing is stored as true, so it is not run again.
    if (lua_isnil(lua, -1)) {
        lua_pop(lua, 1);
        lua_pushboolean(lua, 1);
    }

    lua_pushvalue(lua, -1);
    lua_setfield(lua, -3, name.c_str());

    return 1;
}

// Sets the field `name` of the table on top of the stack to the C function `fn`.
void set_function(lua_State* lua, const char* name, lua_CFunction fn) {
    lua_pushcfunction(lua, fn, name);
    lua_setfield(lua, -2, name);
}

// Sets the field `name` of the table on top of the stack to the string `value`.
void set_string(lua_State* lua, const char* name, const std::string& value) {
    lua_pushlstring(lua, value.data(), value.size());
    lua_setfield(lua, -2, name);
}

// The standard library a script keeps (MODS.md, section 11): no getfenv or setfenv, of os only
// clock, of debug only traceback; print goes to the log.
void restrict_library(lua_State* lua) {
    lua_pushnil(lua);
    lua_setglobal(lua, "getfenv");
    lua_pushnil(lua);
    lua_setglobal(lua, "setfenv");
    lua_pushnil(lua);
    lua_setglobal(lua, "loadstring");
    lua_pushnil(lua);
    lua_setglobal(lua, "dofile");
    lua_pushnil(lua);
    lua_setglobal(lua, "load");
    lua_getglobal(lua, "os");
    lua_getfield(lua, -1, "clock");
    lua_newtable(lua);
    lua_insert(lua, -2);
    lua_setfield(lua, -2, "clock");
    lua_setglobal(lua, "os");
    lua_pop(lua, 1);
    lua_getglobal(lua, "debug");
    lua_getfield(lua, -1, "traceback");
    lua_newtable(lua);
    lua_insert(lua, -2);
    lua_setfield(lua, -2, "traceback");
    lua_setglobal(lua, "debug");
    lua_pop(lua, 1);
    lua_pushcfunction(lua, api_log, "print");
    lua_setglobal(lua, "print");
    lua_pushcfunction(lua, api_require, "require");
    lua_setglobal(lua, "require");
}

// Pushes the `openrac` table for the mod: its manifest's fields, the API's functions, the fields.
void push_openrac(lua_State* lua, State* s) {
    lua_newtable(lua);
    set_string(lua, "game", s->mod.game);
    set_string(lua, "version", s->mod.version);
    set_string(lua, "platform", s->mod.platform);
    set_string(lua, "api", s->mod.api);
    set_function(lua, "log", api_log);
    set_function(lua, "warn", api_warn);
    set_function(lua, "setting", api_setting);
    set_function(lua, "set_setting", api_set_setting);
    set_function(lua, "on_settings", api_on_settings);
    set_function(lua, "hook", api_hook);
    set_function(lua, "before", api_before);
    set_function(lua, "after", api_after);
    set_function(lua, "on_frame", api_on_frame);
    set_function(lua, "on_pad", api_on_pad);
    set_function(lua, "read", api_read);
    set_function(lua, "write", api_write);
    set_function(lua, "key", api_key);
    set_function(lua, "pressed", api_pressed);
    set_function(lua, "mouse", api_mouse);
    set_function(lua, "window", api_window);
    set_function(lua, "pointer", api_pointer);
    set_function(lua, "button_label", api_button_label);
    set_function(lua, "set_motors", api_set_motors);
    set_function(lua, "menu_option_set", api_menu_option_set);
    set_function(lua, "mod_loaded", api_mod_loaded);
    set_function(lua, "take_input", api_take_input);
    set_function(lua, "capture_mouse", api_capture_mouse);
    set_function(lua, "touch_define", api_touch_define);
    set_function(lua, "touch_icon", api_touch_icon);
    set_function(lua, "touch_push", api_touch_push);
    set_function(lua, "touch_hint", api_touch_hint);

    // A binding with no moby layout has no pvars to read.
    if (s->binding->moby != nullptr) {
        set_function(lua, "pvars", api_pvars);
    }

    push_node(lua, tree_of(s->binding));
    lua_setfield(lua, -2, "fields");
}

// Registers the metatables of `openrac.fields` and `openrac.pvars` and the table of required files.
void make_metatables(lua_State* lua) {
    luaL_newmetatable(lua, "openrac.fields");
    lua_pushcfunction(lua, fields_index, "fields.__index");
    lua_setfield(lua, -2, "__index");
    lua_pushcfunction(lua, fields_newindex, "fields.__newindex");
    lua_setfield(lua, -2, "__newindex");
    lua_pushstring(lua, "the game's fields");
    lua_setfield(lua, -2, "__metatable");
    lua_pop(lua, 1);
    luaL_newmetatable(lua, "openrac.pvars");
    lua_pushcfunction(lua, pvars_index, "pvars.__index");
    lua_setfield(lua, -2, "__index");
    lua_pushcfunction(lua, pvars_newindex, "pvars.__newindex");
    lua_setfield(lua, -2, "__newindex");
    lua_pushstring(lua, "a moby's pvars");
    lua_setfield(lua, -2, "__metatable");
    lua_pop(lua, 1);
    lua_newtable(lua);
    lua_setfield(lua, LUA_REGISTRYINDEX, "openrac.modules");
}

// Gives the mod's chain slots back, so other script mods can take them.
void free_links(State* s) {
    // Every link the mod took gives its slot back.
    for (const auto& l : s->links) {
        // A slot is cleared only while it still holds this mod's link.
        if (l->link != nullptr && l->link->runtime == l.get()) {
            l->link->runtime = nullptr;
            l->link->original = nullptr;
        }
    }

    s->links.clear();
}

// Frees everything the mod's state holds: its chain slots, callbacks and Luau state.
void close_state(State* s) {
    free_links(s);
    s->callbacks.clear();

    // A state closed already has nothing left to free.
    if (s->lua != nullptr) {
        lua_close(s->lua);
        s->lua = nullptr;
        s->thread = nullptr;
    }
}

// Opens `st`'s Luau state, sandboxed, with the openrac table, and the sandboxed thread its scripts
// run in.
void open_state(State* st) {
    lua_State* lua = luaL_newstate();

    st->lua = lua;
    lua_callbacks(lua)->userdata = st;
    lua_callbacks(lua)->interrupt = interrupt;
    luaL_openlibs(lua);
    restrict_library(lua);
    make_metatables(lua);
    push_openrac(lua, st);
    lua_setglobal(lua, "openrac");
    luaL_sandbox(lua);
    st->thread = lua_newthread(lua);
    st->thread_ref = lua_ref(lua, -1);
    lua_pop(lua, 1);
    luaL_sandboxthread(st->thread);
}

// Compiles and runs each of `mod`'s scripts in the manifest's order; false, with `reason`, at the
// first failure, which stops the load.
bool run_scripts(State* st, const Mod& mod, std::string& reason) {
    // Each script compiles and runs in turn.
    for (const std::string& script : mod.scripts) {
        // A compile error, or a file that cannot be read, fails the load with its message.
        if (!load_chunk(st, st->thread, script)) {
            const char* message = lua_tostring(st->thread, -1);

            reason =
                std::format("{} does not compile: {}", script, message != nullptr ? message : "");
            lua_pop(st->thread, 1);
            log_line(st, OPENRAC_LOG_ERROR, reason);
            return false;
        }

        // A run-time error or an overrun stops the mod; its stop reason is the load's.
        if (!call(st, 0, 0, script)) {
            reason = st->stop_reason;
            return false;
        }
    }

    return true;
}

// Pushes link `l`'s script function onto `thread`, then original() for a Wrap script and the
// call's arguments; returns the number of arguments pushed.
int push_call(
    lua_State* thread, const openrac_script_point* point, Link* l, const openrac_script_value* args
) {
    lua_getref(thread, l->fn);
    int nargs = point->arg_count;

    // A Wrap script gets original() as its first argument, a closure over this link.
    if (l->mode == Link::Mode::Wrap) {
        lua_pushlightuserdata(thread, l);
        lua_pushcclosurek(thread, call_original, "original", 1, nullptr);
        ++nargs;
    }

    // The call's arguments follow, each as its point's kind.
    for (int i = 0; i < point->arg_count; ++i) {
        push_value(thread, point->arg_kinds[i], args[i]);
    }

    return nargs;
}

// Sets `result` from a Wrap script's call (`ok` its outcome); returns whether the hook handled the
// call, so the thunk need not run the original.
bool wrap_result(
    lua_State* thread,
    const openrac_script_point* point,
    const Link* l,
    bool ok,
    openrac_script_value* result
) {
    // The script stopped on an error or its budget.
    if (!ok) {
        // A script that stopped before its original ran: the original still runs (the thunk
        // calls it); after it did, its result stands.
        *result = l->result;
        return l->called;
    }

    // A point with a result asked the script for one: a number stands in for the original's; nil,
    // or any other type, keeps the one the original gave, or none.
    if (point->result_kind != OPENRAC_SV_VOID) {
        // A number becomes the result: in `f` for a float point, in `i` for any other kind.
        if (lua_isnumber(thread, -1)) {
            *result =
                point->result_kind == OPENRAC_SV_F32
                    ? openrac_script_value{0, lua_tonumber(thread, -1)}
                    : openrac_script_value{static_cast<int64_t>(lua_tonumber(thread, -1)), 0.0};
        } else {
            *result = l->result;
        }

        lua_pop(thread, 1);
    }

    return true;
}

}  // namespace

bool load(
    const Mod& mod,
    const openrac_script_binding* binding,
    const Services& services,
    std::string& reason
) {
    // A game with no binding has no hook points or fields for a script.
    if (binding == nullptr) {
        reason = "this OpenRAC runs no scripts for this game";
        return false;
    }

    auto s = std::make_unique<State>();

    s->mod = mod;
    s->services = services;
    s->binding = binding;

    // The manifest's version picks the disc whose addresses the fields use; none leaves -1.
    for (int i = 0; i < binding->disc_count; ++i) {
        // The manifest's version names this disc.
        if (mod.version == binding->discs[i]) {
            s->disc = i;
        }
    }

    State* st = s.get();

    g_states.push_back(std::move(s));
    crash::set_running_script(&g_running);
    open_state(st);
    st->loading = true;
    const bool ok = run_scripts(st, mod, reason);

    st->loading = false;

    // A failed load frees the state and the slots it took.
    if (!ok) {
        close(mod.handle);
        return false;
    }

    return true;
}

void close(openrac_mod* handle) {
    // Finds the mod's state by its handle.
    for (auto it = g_states.begin(); it != g_states.end(); ++it) {
        // Only the mod with this handle is closed.
        if ((*it)->mod.handle == handle) {
            close_state(it->get());
            g_states.erase(it);
            return;
        }
    }
}

void reset() {
    // Each state frees its slots and Luau state before the list goes.
    for (auto& s : g_states) {
        close_state(s.get());
    }

    g_states.clear();
    g_running = nullptr;
}

int state_count() {
    int n = 0;

    // Counts only the states with a Luau state still open.
    for (const auto& s : g_states) {
        n += s->lua != nullptr ? 1 : 0;
    }

    return n;
}

void set_budget_ms(double ms) {
    g_budget_ms = ms;
}

namespace {

// A link's call under way (Link's args, result and called), put back as it was when a call of the
// link ends, by any way out, an exception's included: calls nest, and the outer call goes on with
// its own.
class SavedCall {
public:
    // Saves the link's call state, to be put back when this object goes.
    explicit SavedCall(Link& link)
        : m_link(&link),
          m_args(link.args),
          m_result(link.result),
          m_called(link.called) {}

    // Puts the saved call state back on the link.
    ~SavedCall() {
        m_link->args = m_args;
        m_link->result = m_result;
        m_link->called = m_called;
    }

    SavedCall(const SavedCall&) = delete;
    SavedCall& operator=(const SavedCall&) = delete;
    SavedCall(SavedCall&&) = delete;
    SavedCall& operator=(SavedCall&&) = delete;

private:
    // The link whose call state is saved.
    Link* m_link;
    // The saved arguments, result and whether the original ran.
    const openrac_script_value* m_args;
    openrac_script_value m_result;
    bool m_called;
};

// openrac_script_dispatch's body: runs the script of `link` for one call of its hook point. May
// throw (a hook point's call, Luau outside a protected call, an allocation); the entry point stops
// it there.
int dispatch(
    const openrac_script_point* point,
    openrac_script_link* link,
    const openrac_script_value* args,
    openrac_script_value* result
) {
    auto* l = static_cast<Link*>(link->runtime);

    // With no link, a stopped mod or a closed state, the thunk calls the original itself.
    if (l == nullptr || l->state->stopped || l->state->thread == nullptr) {
        return 0;
    }

    State* s = l->state;
    lua_State* thread = s->thread;
    // Calls nest: what the outer call of this link had is put back after.
    const SavedCall saved(*l);

    l->args = args;
    l->called = false;
    l->result = openrac_script_value{0, 0.0};
    const std::string where = std::format("hook {}", point->name);
    bool handled = true;

    // An After script runs once the original has, and sees its result.
    if (l->mode == Link::Mode::After) {
        point->call(link->original, args, result);
        l->called = true;
    }

    const int nargs = push_call(thread, point, l, args);

    // Only a Wrap script's return value can stand in for the original's result.
    const int nresults =
        l->mode == Link::Mode::Wrap && point->result_kind != OPENRAC_SV_VOID ? 1 : 0;
    const bool ok = call(s, nargs, nresults, where);

    // A Wrap script decides the result; Before runs the original after the script.
    if (l->mode == Link::Mode::Wrap) {
        handled = wrap_result(thread, point, l, ok, result);
    } else if (l->mode == Link::Mode::Before) {
        // A Before script ran first; now the original runs with the call's arguments.
        point->call(link->original, args, result);
    }

    return handled ? 1 : 0;
}

}  // namespace

}  // namespace openrac::mods::scripts

// The runtime's side of every link's function (openrac/script_binding.h). An exception from the
// call is reported to the log, and the link's original is called as it is (0): the contract's
// value for no script there (CODING_CONVENTIONS.md, section 13.4).
extern "C" int openrac_script_dispatch(
    const openrac_script_point* point,
    openrac_script_link* link,
    const openrac_script_value* args,
    openrac_script_value* result
) {
    // c_boundary::call runs the lambda at once on this thread and turns a throw into the 0 result.
    return openrac::c_boundary::call("openrac_script_dispatch", 0, [&] {
        return openrac::mods::scripts::dispatch(point, link, args, result);
    });
}
