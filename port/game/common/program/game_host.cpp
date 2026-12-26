// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The host's side of game_host.h: what the game's C and the library replacements call in the
// program that runs them (a crash, a warning, each frame's vertical blank, the display list, the
// images it uploads and reads back, what its renderers drew, the movies, the pad). Every game's
// program has these, with a window or without: without one (no OPENRAC_FRONTEND) a frame is only
// paced and what the window would draw is dropped.
//
// The state these share with the rest of the program (the frame count, the display list sent, the
// window's presence) is main.cpp's, through program/program.h. The two long bodies, the vertical
// blank's and the movie player's, are program/vsync.cpp's and program/movie.cpp's (program::end_game_tick,
// program::play_movie); the entry points here call them.
//
// The definitions sit inside openrac::program so that they name the port's modules as the rest of
// the program does. A function with C linkage is one function whatever namespace declares it, so
// each is the one game_host.h declares, with the same symbol.
//
// Each entry point runs its body through the C-boundary wrapper (common/c_boundary.h, conventions
// section 13.4): an exception stops there, is written to the log under the entry point's name, and
// the game gets the value game_host.h gives for no window (0, 1 for
// openrac_game_picture_wider), 0 from the pad (none connected), and 0 from openrac_game_vsync,
// for which game_host.h says none. The game's C goes on as it would without the window's answer.
// openrac_game_crash ends the program even then.

#include "openrac/game_host.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string>
#include <vector>

#include "common/c_boundary.h"
#include "common/crash.h"
#include "common/log.h"
#include "mod_play.h"
#include "mods.h"
#include "openrac/game_copy.h"
#include "openrac/guest.h"
#include "openrac/memory.h"
#include "openrac/picture.h"
#include "program/program.h"

#ifdef OPENRAC_FRONTEND
#include "debug/overlay.h"
#include "frontend.h"
#include "game/common/frontend/game_image_sources.h"
#include "game/common/frontend/list_stream.h"
#include "options_menu.h"
#include "polaris/assets/textures/masked_pictures.h"
#include "polaris/assets/textures/texture.h"
#include "polaris/features/direct/frame_snapshot.h"
#include "polaris/features/scene/moby_pose.h"
#include "settings.h"
#endif

#ifndef OPENRAC_FRONTEND
// A headless game has no enhanced simulation to replace the original water.
int openrac_game_enhanced_water(void) {
    return 0;
}

// A game may install its menu callbacks even when no frontend can display mod pages.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): a frozen C symbol of the game's contract (openrac/game_host.h)
const openrac_mod_pages_host* openrac_game_mod_pages = nullptr;

// No mod pages are offered by a headless frontend.
int openrac_mod_pages_items(int) {
    return 0;
}

// An absent item has an empty label when the caller supplied a writable buffer.
int openrac_mod_pages_label(int, int, char* out, int size) {
    // Keep invalid or empty buffers untouched, as the windowed implementation does.
    if (out != nullptr && size > 0) {
        out[0] = '\0';
    }

    return 0;
}

// The contract's fallback slot is Options (2), with no headless mod items.
int openrac_mod_pages_after(int) {
    return 2;
}

// No mod page is on screen without the frontend, so the caller keeps its own menu.
int openrac_mod_pages_view_of(openrac_mod_pages_view*) {
    return 0;
}

// Nothing is drawn over a headless game, so no mod draws its rows.
int openrac_menu_rows_options(int, int, int, int, const openrac_menu_row_box*) {
    return 0;
}

// The same for a mod's page.
int openrac_menu_rows_mod_page(int, int, const openrac_menu_row_box*) {
    return 0;
}

// And for the memory card page's labels.
int openrac_menu_rows_save_marks(const int*, int, const openrac_menu_row_box*) {
    return 0;
}
#endif

namespace openrac::program {
namespace {

// The game memory at `address` as a `T`, the address G (openrac/guest.h) gives, typed.
template <typename T>
T* guest_at(gaddr address) {
    return reinterpret_cast<T*>(openrac_guest_base + address);
}

#ifdef OPENRAC_FRONTEND
// [verbose log] The first pad's buttons each time they change, and its sticks when one moves far.
// Compiled with the window only: without one, no pad is read.
void log_pad(int port, const uint16_t* buttons, const uint8_t analog[4]) {
    // The last state logged: every button let go (active low), the sticks at rest (0x80).
    static uint16_t last = 0xFFFF;
    static uint8_t last_analog[4] = {0x80, 0x80, 0x80, 0x80};

    // Only the first pad is logged, and only in the verbose log.
    if (port != 0 || !log::verbose_on()) {
        return;
    }

    bool moved = false;

    // A stick moved far: 0x30 of its 0 to 255 range, past a resting stick's drift.
    for (int i = 0; i < 4; ++i) {
        moved = moved || std::abs(int(analog[i]) - int(last_analog[i])) >= 0x30;
    }

    // Nothing changed enough to log.
    if (*buttons == last && !moved) {
        return;
    }

    last = *buttons;
    std::memcpy(last_analog, analog, 4);
    log::verbose(
        "frame {}: pad 0 buttons {:#06x} (active low), sticks {} {} {} {}",
        g_frame,
        *buttons,
        analog[0],
        analog[1],
        analog[2],
        analog[3]
    );
}
#endif

// The pad's report as the pad library builds it (lib/pad.c's scePad2Read: buttons, the sticks,
// twelve pressures), through the mods' callbacks, back into buttons and sticks: for the port's own
// readers of the pad (the movie player), so a mod's keys skip a movie as the pad's Start does.
const unsigned kPressureBit[12] = {5, 7, 4, 6, 12, 13, 14, 15, 10, 11, 8, 9};

// Builds the 18-byte report in `out` from `buttons` and `analog`: the buttons in bytes 0 and 1,
// the sticks in 2 to 5, and the twelve pressures from 6 (0xFF pressed, 0 let go).
void report_from(uint16_t buttons, const uint8_t analog[4], uint8_t out[18]) {
    out[0] = static_cast<uint8_t>(buttons);
    out[1] = static_cast<uint8_t>(buttons >> 8);
    std::memcpy(out + 2, analog, 4);

    // A pressed button (its bit clear, active low) reads as pressed all the way.
    for (int n = 0; n < 12; ++n) {
        out[6 + n] = (buttons >> kPressureBit[n]) & 1 ? 0 : 0xFF;
    }
}

#ifdef OPENRAC_FRONTEND
// Sets the twelve pressures of the `size`-byte `report` from 6 to what the skip and the menus did:
// `before` is the buttons before the skip, `skipped` after it, `after` after the menus (active
// low, as report_from has them).
void press_after_mods(
    uint8_t* report, int size, uint16_t before, uint16_t skipped, uint16_t after
) {
    // One pressure a button, as far as the report has room.
    for (int n = 0; n < 12 && 6 + n < size; ++n) {
        // A button the skip pressed: let go before it, pressed after.
        if (((before & ~skipped) >> kPressureBit[n]) & 1) {
            report[6 + n] = 0xFF;
        }

        // A button a menu took: pressed after the skip, let go after the menus.
        if (((after & ~skipped) >> kPressureBit[n]) & 1) {
            report[6 + n] = 0;
        }
    }
}
#endif

}  // namespace

extern "C" {

void openrac_game_crash(const char* reason) {
    // Reported to the log, the wrapper's default, never back to this function, so that a throw
    // while the report is written cannot recurse; the program ends whatever happened.
    c_boundary::call("openrac_game_crash", [&] {
        log::error("{}", reason);
        crash::report(reason, crash::Kind::Trap);
    });
    std::_Exit(3);
}

void openrac_game_warn(const char* message) {
    c_boundary::call("openrac_game_warn", [&] { log::warn("{}", message); });
}

void openrac_game_note(const char* message) {
    c_boundary::call("openrac_game_note", [&] { log::info("{}", message); });
}

void openrac_game_moby_colour(gaddr object, unsigned colour) {
    c_boundary::call("openrac_game_moby_colour", [&] {
#ifdef OPENRAC_FRONTEND
        // Without a window there is no moby to colour.
        if (g_window) {
            frontend::moby_colour(object, colour, openrac_game_loaded_overlay());
        }
#else
        (void)object;
        (void)colour;
#endif
    });
}

// hostgen namespaces external calls from translated game C with game_.
extern "C" void game_openrac_game_moby_colour(unsigned object, unsigned colour) {
    c_boundary::call("game_openrac_game_moby_colour", [&] {
        openrac_game_moby_colour(object, colour);
    });
}

// The options a game keeps itself are the settings file's (settings::game_option). A program
// without a window has no settings file (settings.cpp is the window's): it remembers none, and
// the game gets `fallback`.
int openrac_game_option(const char* key, int fallback) {
    return c_boundary::call("openrac_game_option", fallback, [&] {
#ifdef OPENRAC_FRONTEND
        return settings::game_option(key, fallback);
#else
        (void)key;
        return fallback;
#endif
    });
}

void openrac_game_set_option(const char* key, int value) {
    c_boundary::call("openrac_game_set_option", [&] {
#ifdef OPENRAC_FRONTEND
        settings::set_game_option(key, value);
#else
        (void)key;
        (void)value;
#endif
    });
}

// Share the Multiplayer editor's eight strings and update the copy used when sending chat.
const char* openrac_game_quick_phrase(int id, const char* text) {
    return c_boundary::call("openrac_game_quick_phrase", "", [&]() -> const char* {
#ifdef OPENRAC_FRONTEND
        auto& phrases = settings::get().quick_phrases;
        const auto index = static_cast<std::size_t>(id);

        // A wire id never indexes a different setting.
        if (index >= phrases.size()) {
            return "";
        }

        auto& saved = phrases[index];

        // The file and the chat sender both hold at most 128 bytes.
        if (text && saved != text) {
            auto& live = openrac_online.hud.phrases[index];
            const std::string_view message{text};

            // Reject control bytes that could split a line of the settings file.
            if (message.size() < sizeof live
                && std::none_of(message.begin(), message.end(), [](unsigned char c) {
                       return c < 32 || c == 127;
                   })) {
                saved = message;
                std::memcpy(live, saved.c_str(), saved.size() + 1);
                settings::save();
            }
        }

        return saved.c_str();
#else
        (void)id;
        (void)text;
        return "";
#endif
    });
}

void openrac_game_draw(unsigned layers) {
    c_boundary::call("openrac_game_draw", [&] {
        g_draws |= layers;
        g_reports_draws = true;
#ifdef OPENRAC_FRONTEND
        // In a split-screen view: the layers that player's world has.
        if (g_window) {
            frontend::recorder::view_layers(layers);
        }

        // The world's terrain: the camera it is drawn with is the frame's world camera.
        if (g_window && (layers & OPENRAC_DRAW_TERRAIN) != 0) {
            const auto* ram = runtime::Memory::get().base();
            frontend::world_drawn(
                std::span<const std::uint8_t>(ram, runtime::Memory::get().ram_size())
            );
        }
#endif
    });
}

void openrac_game_world_view(void) {
    c_boundary::call("openrac_game_world_view", [&] {
#ifdef OPENRAC_FRONTEND
        // Only the window draws a world; its camera is the frame's world camera.
        if (g_window) {
            const auto* ram = runtime::Memory::get().base();
            frontend::world_drawn(
                std::span<const std::uint8_t>(ram, runtime::Memory::get().ram_size())
            );
        }
#endif
    });
}

void openrac_game_world_under_menu(void) {
    c_boundary::call("openrac_game_world_under_menu", [&] {
#ifdef OPENRAC_FRONTEND
        // Only the window draws the world under a menu.
        if (g_window) {
            frontend::world_under_menu();
        }
#endif
    });
}

int openrac_game_vsync(void) {
    return c_boundary::call("openrac_game_vsync", 0, [&]() -> int { return end_game_tick(); });
}

void openrac_game_tick_boundary(void) {
    c_boundary::call("openrac_game_tick_boundary", [&] {
        mods::tick_boundary(static_cast<std::uint32_t>(g_frame));
    });
}

void openrac_game_dma_send(gaddr channel, gaddr tag) {
    c_boundary::call("openrac_game_dma_send", [&] {
        // A frame sent to VIF1 with no vertical blank waited for since the last one: on the console
        // the loop is paced by the DMA and the interrupts (the title loop never calls sceGsSyncV), so
        // the frame ends here, with the vertical blank's handlers, as if the hardware had done it.
        if (channel == 0x10009000u) {
            // The frame ends here only when no vertical blank was waited for since the last send,
            // and not inside a picture the game said spans its sends: that one ends at the blank the
            // game waits for. A blank here too would hold the game up a tick a send.
            if (!g_vsync_since_kick) {
                // Inside such a picture the window copies the list sent before this one now: the
                // game builds the next list in its buffer.
                if (g_picture_lists.send_within()) {
#ifdef OPENRAC_FRONTEND
                    // Only the window draws the lists.
                    if (g_window) {
                        frontend::keep_sent_list(
                            {runtime::Memory::get().base(), runtime::Memory::get().ram_size()},
                            g_chain
                        );
                    }
#endif
                } else {
                    openrac_game_vsync();
                    openrac_game_run_vsync_handlers();
                    openrac_game_tick_boundary();
                }
            }

            // The frame's list. What goes to VIF0 (Going Commando's VU0 programs, which it sends in
            // the middle of a frame) is not one.
            g_chain = tag;
            g_vsync_since_kick = false;
        }

        log::debug("frame {}: DMA chain at {:#010x} to channel {:#010x}", g_frame, tag, channel);
    });
}

void openrac_game_picture_spans_sends(void) {
    c_boundary::call("openrac_game_picture_spans_sends", [] { g_picture_lists.span_sends(); });
}

void openrac_game_set_display(const openrac_game_display* d) {
    c_boundary::call("openrac_game_set_display", [&] {
        // The display last logged, so that each change is logged once.
        static openrac_game_display last{};

        // Only a change is logged and moves the draw buffer.
        if (std::memcmp(&last, d, sizeof(last)) != 0) {
            last = *d;
            log::info(
                "display: {}x{} at page {} (width {}), format {:#x}, at {},{}",
                d->width,
                d->height,
                d->frame_base,
                d->frame_width,
                d->psm,
                d->x,
                d->y
            );
            // The draw buffer follows the display buffer: a 512-line display (PAL) puts it at block
            // 0x1000, 448 lines tall, the 448-line one of a 60 Hz mode at 0xE00, 416 lines tall. Missed,
            // the game's copy of the draw buffer into the display was drawn from an empty texture over
            // the picture (the PAL game in its 60 Hz mode showed its menus over black), and the frame
            // the pause menu reads back came out 32 lines short (a black band at the bottom).
#ifdef OPENRAC_FRONTEND
            // Display changes replace globals read by the pending snapshot, so drain it first.
            if (d->frame_width > 0 && d->height > 0 && frontend::finish_render()) {
                const std::uint32_t named = frontend::draw_buffer_block();
                renderer::set_draw_buffer_block(
                    named != 0 ? named
                               : static_cast<std::uint32_t>(d->frame_base) * 32
                                     + static_cast<std::uint32_t>(d->height * d->frame_width),
                    d->height >= 512 ? 448 : 416
                );
            }
#endif
        }
    });
}

// The video mode the game asks the console for (sceGsResetGraph, SetGsCrt): 2 is NTSC, 60 fields a
// second, 3 is PAL, 50. The game's tick is one field: a PAL game that changes to its 60 Hz mode
// counts its time in sixtieths from then on (rac1/pal: func_002157C0 sets the time base when a
// level starts). The port keeps such a game in that mode and ticks it 59.94 times a second; a disc
// whose code is written for 50 (Going Commando's PAL) ticks 50 (openrac_game.tick_rate).
void openrac_game_set_video_mode(int interlace, int mode, int field_mode) {
    c_boundary::call("openrac_game_set_video_mode", [&] {
        const char* note = "";

        // Mode 3 is the PAL mode; the note says whether the port runs it at 50 or keeps 60.
        if (mode == 3) {
            note = tick_rate() == 50 ? " (PAL 50 Hz)" : " (PAL 50 Hz: the port keeps 60)";
        }

        // Logged only: the port paces the game at field_rate() whatever the mode.
        log::info(
            "video mode {:#x} (interlace {}, field mode {}){}", mode, interlace, field_mode, note
        );
    });
}

#ifdef OPENRAC_FRONTEND
// C++ helpers inside the file's C contract: they keep C++ linkage.
extern "C++" {
namespace {

// The console's 32 MB of game memory: what the PS2 model holds of an expanded-memory level.
constexpr std::size_t kModelRamBytes = std::size_t{32} << 20;

// The game memory the model gets for a routine that reads more than can be named.
std::span<const std::uint8_t> list_ram() {
    return {
        guest_at<const std::uint8_t>(0),
        std::min<std::size_t>(openrac_guest_ram_size, kModelRamBytes)
    };
}

// A call's head as the stream writes it: entry, arguments, gp and the list pointer's address.
std::array<std::uint32_t, 6> list_head(const openrac_game_list_routine& call) {
    return {call.entry, call.a0, call.a1, call.a2, call.gp, call.list_pointer};
}

// The list pointer's value as the list walk sees its tags (the same memory by another address).
std::uint32_t list_place(const openrac_game_list_routine& call) {
    return openrac_guest_ram_address_for_size(
        *guest_at<const std::uint32_t>(call.place),
        static_cast<std::uint32_t>(openrac_guest_ram_size)
    );
}

// Hands a texture upload to `send` (the list stream's write_image or the window's upload_image,
// which take the same fields), with the pixels' bytes as the upload's format and size give them.
template <typename Send>
void send_image(const openrac_game_image& image, const Send& send) {
    const std::size_t bytes =
        renderer::image_bytes(static_cast<std::uint8_t>(image.psm), image.width, image.height);
    send(
        static_cast<std::uint32_t>(image.base),
        static_cast<std::uint32_t>(image.width_units),
        static_cast<std::uint8_t>(image.psm),
        static_cast<std::uint32_t>(image.x),
        static_cast<std::uint32_t>(image.y),
        static_cast<std::uint32_t>(image.width),
        static_cast<std::uint32_t>(image.height),
        std::span<const std::uint8_t>(guest_at<const std::uint8_t>(image.pixels), bytes)
    );
}

}  // namespace
}  // extern "C++"
#endif

int openrac_game_list_armed(void) {
#ifdef OPENRAC_FRONTEND
    return frontend::list_stream::armed() ? 1 : 0;
#else
    return 0;
#endif
}

long openrac_game_since_control(void) {
#ifdef OPENRAC_FRONTEND
    return static_cast<long>(frontend::since_control());
#else
    return -1;
#endif
}

void openrac_game_list_call(
    const openrac_game_list_routine* call, const unsigned* ranges, int count
) {
#ifdef OPENRAC_FRONTEND
    // Only the renderer tests record calls; a negative count is a caller's mistake.
    if (call == nullptr || !frontend::list_stream::armed() || count < 0) {
        return;
    }

    // No ranges: the routine reads more than can be named, so the model gets the whole memory.
    if (count == 0) {
        frontend::list_stream::write_memory(list_ram());
    }

    std::vector<std::uint32_t> pairs;
    std::vector<std::uint8_t> memory;

    // Each range is a triple: the address in the model, the address here, the size.
    for (int i = 0; i < count; ++i) {
        const std::size_t at = std::size_t{3} * static_cast<std::size_t>(i);
        const std::uint32_t address = ranges[at];
        const std::uint32_t from = ranges[at + 1];
        const std::uint32_t size = ranges[at + 2];

        pairs.push_back(address);
        pairs.push_back(size);
        const auto* bytes = guest_at<const std::uint8_t>(from);

        memory.insert(memory.end(), bytes, bytes + size);
    }

    frontend::list_stream::write_call(list_head(*call), pairs, memory, list_place(*call));
#else
    (void)call, (void)ranges, (void)count;
#endif
}

void openrac_game_list_call_uploads(
    const openrac_game_list_routine* call, const openrac_game_list_uploads* uploads
) {
#ifdef OPENRAC_FRONTEND
    // Only the renderer tests record calls.
    if (call == nullptr || uploads == nullptr || !frontend::list_stream::armed()) {
        return;
    }

    frontend::list_stream::write_memory(list_ram());
    const std::array<std::uint32_t, 4> paging{
        uploads->routine, uploads->queue, uploads->cursor, uploads->lead
    };
    frontend::list_stream::write_call(list_head(*call), {}, {}, list_place(*call), paging);
#else
    (void)call, (void)uploads;
#endif
}

void openrac_game_load_image(const openrac_game_image* image) {
    c_boundary::call("openrac_game_load_image", [&] {
        log::debug(
            "texture upload {}x{} format {:#x} to block {}",
            image->width,
            image->height,
            image->psm,
            image->base
        );
#ifdef OPENRAC_FRONTEND
        // The model needs the upload too: it goes around the list, so it is a record of its own.
        if (frontend::list_stream::armed() && image->width > 0 && image->height > 0) {
            send_image(*image, [](auto... fields) {
                frontend::list_stream::write_image(fields...);
            });
        }

        // The window keeps the upload in its copy of the GS memory; an empty one is not kept.
        if (g_window && image->width > 0 && image->height > 0) {
            send_image(*image, [](auto... fields) { frontend::upload_image(fields...); });
        }
#endif
    });
}

void openrac_game_store_image(const openrac_game_image* image) {
    c_boundary::call("openrac_game_store_image", [&] {
        // An empty image has nothing to read back.
        if (image->width <= 0 || image->height <= 0) {
            return;
        }

        // The game reads back 4 bytes a pixel (RGBA).
        const std::size_t bytes =
            static_cast<std::size_t>(image->width) * static_cast<std::size_t>(image->height) * 4;
        auto* out = guest_at<std::uint8_t>(image->pixels);
#ifdef OPENRAC_FRONTEND
        // The window answers from its copy of the GS memory when it has the image.
        if (g_window
            && frontend::store_image(
                static_cast<std::uint32_t>(image->base),
                static_cast<std::uint32_t>(image->width_units),
                static_cast<std::uint8_t>(image->psm),
                image->x,
                image->y,
                image->width,
                image->height,
                std::span<std::uint8_t>(out, bytes)
            )) {
            return;
        }
#endif
        // Nothing to answer with: black, as an empty frame buffer reads.
        if (image->psm == 0) {
            std::memset(out, 0, bytes);
        }
    });
}

int openrac_game_play_movie(uint32_t lsn, uint32_t bytes, int channel, int start_skips) {
    return c_boundary::call("openrac_game_play_movie", 0, [&]() -> int {
        return play_movie(lsn, bytes, channel, start_skips);
    });
}

int openrac_game_play_movie_over(
    uint32_t lsn,
    uint32_t bytes,
    int channel,
    int start_skips,
    void (*overlay)(const uint8_t* rgba, int width, int height, int blanks)
) {
    return c_boundary::call("openrac_game_play_movie_over", 0, [&]() -> int {
        return play_movie(lsn, bytes, channel, start_skips, overlay);
    });
}

int openrac_game_mobys_drawn(gaddr first, int count) {
    return c_boundary::call("openrac_game_mobys_drawn", 0, [&]() -> int {
#ifdef OPENRAC_FRONTEND
        // Only the window draws the mobys; without one the game gets 0 and keeps its packets.
        if (g_window && count > 0) {
            const auto* ram = runtime::Memory::get().base();
            frontend::mobys_drawn(
                std::span<const std::uint8_t>(ram, runtime::Memory::get().ram_size()), first, count
            );
            // The console's arena keeps the retail limit (its marker held a byte); an expanded one
            // a halfword.
            const bool expanded = runtime::Memory::get().ram_size() > GUEST_RAM_SIZE;
            return count <= (expanded ? 0xFFFF : 0xFF) ? 1 : 0;
        }
#else
        (void)first;
        (void)count;
#endif
        return 0;
    });
}

void openrac_game_effect_quad(const openrac_game_quad* quad) {
    c_boundary::call("openrac_game_effect_quad", [&] {
#ifdef OPENRAC_FRONTEND
        // Only the window draws effects.
        if (g_window) {
            const auto* ram = runtime::Memory::get().base();
            frontend::effect_quad(
                std::span<const std::uint8_t>(ram, runtime::Memory::get().ram_size()), *quad
            );
        }
#else
        (void)quad;
#endif
    });
}

void openrac_game_water_explosion(const float position[3], float radius, float strength) {
    c_boundary::call("openrac_game_water_explosion", [&] {
#ifdef OPENRAC_FRONTEND
        // Only the window's water feels the blast.
        if (g_window) {
            frontend::water_explosion(position, radius, strength);
        }
#else
        (void)position;
        (void)radius;
        (void)strength;
#endif
    });
}

void openrac_game_sky_shell(int shell, const float* matrix) {
    c_boundary::call("openrac_game_sky_shell", [&] {
#ifdef OPENRAC_FRONTEND
        // Only the window draws the sky.
        if (g_window) {
            frontend::sky_shell(shell, matrix);
        }
#else
        (void)shell;
        (void)matrix;
#endif
    });
}

int openrac_game_rac1_weapon_hud_icon(int native_icon) {
    return c_boundary::call("openrac_game_rac1_weapon_hud_icon", 0, [&]() {
        return mods::rac1_weapon_hud_icon(native_icon);
    });
}

int openrac_game_ammo_panel_offset(int handle, int* x, int* y) {
    return c_boundary::call("openrac_game_ammo_panel_offset", 0, [&]() -> int {
        return x != nullptr && y != nullptr && mods::ammo_panel_offset(handle, *x, *y);
    });
}

int openrac_game_hud_hidden(void) {
    return c_boundary::call("openrac_game_hud_hidden", 0, [&]() -> int {
        return mods::hud_hidden() ? 1 : 0;
    });
}

int openrac_game_hud_texts(openrac_game_hud_text* out, int max) {
    return c_boundary::call("openrac_game_hud_texts", 0, [&]() -> int {
        const std::vector<openrac_hud_text> lines = mods::hud_texts();
        const int n = static_cast<int>(lines.size());

        // As many as `out` holds are copied; the count returned is all of them.
        for (int i = 0; out != nullptr && i < n && i < max; ++i) {
            const openrac_hud_text& l = lines[static_cast<std::size_t>(i)];
            openrac_game_hud_text& o = out[i];
            std::memcpy(o.text, l.text, sizeof o.text);
            o.text[sizeof o.text - 1] = '\0';
            o.x = l.x;
            o.y = l.y;
            o.scale = l.scale;
            // The colour as one word, red in the low byte.
            o.rgba = static_cast<std::uint32_t>(l.rgba[0])
                     | static_cast<std::uint32_t>(l.rgba[1]) << 8
                     | static_cast<std::uint32_t>(l.rgba[2]) << 16
                     | static_cast<std::uint32_t>(l.rgba[3]) << 24;
            o.flags = l.flags;
        }
        return n;
    });
}

int openrac_game_hud_side(void) {
    return c_boundary::call("openrac_game_hud_side", 0, [&]() -> int {
#ifdef OPENRAC_FRONTEND
        // Only the window places the HUD; without one the game gets 0.
        if (g_window) {
            return frontend::hud_side();
        }
#endif
        return 0;
    });
}

float openrac_game_view_opened(void) {
    return c_boundary::call("openrac_game_view_opened", 1.0f, [&]() -> float {
#ifdef OPENRAC_FRONTEND
        // Only the window opens a view; without one it is open all the way (1).
        if (g_window) {
            return frontend::view_opened();
        }
#endif
        return 1.0f;
    });
}

float openrac_game_picture_wider(void) {
    return c_boundary::call("openrac_game_picture_wider", 1.0f, [&]() -> float {
#ifdef OPENRAC_FRONTEND
        // Only the window can be wider than the game's picture; without one it is not (1).
        if (g_window) {
            return frontend::picture_wider();
        }
#endif
        return 1.0f;
    });
}

void openrac_game_scene_crop(int wanted) {
    c_boundary::call("openrac_game_scene_crop", [&] {
#ifdef OPENRAC_FRONTEND
        // Only the window crops a scene.
        if (g_window) {
            frontend::set_scene_crop(wanted != 0);
        }
#else
        (void)wanted;
#endif
    });
}

int openrac_game_cutscenes_framed(void) {
    return c_boundary::call("openrac_game_cutscenes_framed", 0, [&]() -> int {
#ifdef OPENRAC_FRONTEND
        // Only a picture more than 1% wider than the game's has anything to frame.
        if (g_window) {
            return !settings::get().expanded_cutscenes && openrac_game_picture_wider() > 1.01f ? 1
                                                                                               : 0;
        }
#endif
        return 0;
    });
}

void openrac_game_particle(
    const uint8_t* record, uint32_t pixels, uint32_t clut, int log2_side, uint32_t id
) {
    c_boundary::call("openrac_game_particle", [&] {
#ifdef OPENRAC_FRONTEND
        // Only the window draws particles.
        if (g_window) {
            const auto* ram = runtime::Memory::get().base();
            frontend::particle(
                std::span<const std::uint8_t>(ram, runtime::Memory::get().ram_size()),
                record,
                pixels,
                clut,
                log2_side,
                id
            );
        }
#else
        (void)record;
        (void)pixels;
        (void)clut;
        (void)log2_side;
        (void)id;
#endif
    });
}

void openrac_game_sky_sprite(const uint8_t* record, uint64_t tex0) {
    c_boundary::call("openrac_game_sky_sprite", [&] {
#ifdef OPENRAC_FRONTEND
        // Only the window draws the sky.
        if (g_window) {
            frontend::sky_sprite(record, tex0);
        }
#else
        (void)record;
        (void)tex0;
#endif
    });
}

void openrac_game_moby_chain(gaddr moby, gaddr marks) {
    c_boundary::call("openrac_game_moby_chain", [&] {
#ifdef OPENRAC_FRONTEND
        const auto* ram = runtime::Memory::get().base();
        const auto* mark = guest_at<const std::uint8_t>(marks);
        const auto pose = scene::moby_pose_matrices(
            std::span<const std::uint8_t>(ram, runtime::Memory::get().ram_size()),
            moby,
            std::span(mark, mark[0x7F])
        );
        // The marks' byte 0x7F is the joint count (game_host.h); never more than the pose has.
        const std::size_t count = std::min<std::size_t>(mark[0x7F], pose.size());

        // Each marked joint's matrix goes to the scratchpad at 0x70000000, 0x40 bytes a joint.
        for (std::size_t j = 0; j < count; ++j) {
            // A joint not marked keeps what the game wrote.
            if (mark[j] != 0) {
                std::memcpy(G(0x70000000u + static_cast<gaddr>(j) * 0x40), pose[j].data(), 0x40);
            }
        }
#else
        (void)moby;
        (void)marks;
#endif
    });
}

void openrac_game_moby_local_pose(gaddr moby) {
    c_boundary::call("openrac_game_moby_local_pose", [&] {
#ifdef OPENRAC_FRONTEND
        const auto mods = scene::extra_joint_modifiers(moby);

        // No modifier on this moby: the game's pose stands.
        if (mods.empty()) {
            return;
        }
        // The moby's class is at +0x24 and its joint count at the class's +0x08 (assumed).
        const gaddr cls = *guest_at<const gaddr>(moby + 0x24);

        // A moby with no class has no joints to change.
        if (cls == 0) {
            return;
        }
        const unsigned joints = *guest_at<const std::uint8_t>(cls + 0x08);

        // As moby_animation.cpp's evaluate_keys applies a mode 0 modifier: q * rotation, the scale
        // multiplied, the translation added.
        for (const auto& m : mods) {
            // Only a mode 0 modifier on a joint the class has, below the marks' 0x7F, is applied.
            if (m.joint >= joints || m.joint >= 0x7F || m.mode != 0) {
                continue;
            }
            // The joint's scratchpad record: the quaternion, the scale, the translation.
            auto* rec = guest_at<float>(0x70000000u + static_cast<gaddr>(m.joint) * 0x40);
            const float q[4] = {rec[0], rec[1], rec[2], rec[3]};
            const auto& r = m.quat;
            rec[0] = q[3] * r[0] + r[3] * q[0] + (q[1] * r[2] - q[2] * r[1]);
            rec[1] = q[3] * r[1] + r[3] * q[1] + (q[2] * r[0] - q[0] * r[2]);
            rec[2] = q[3] * r[2] + r[3] * q[2] + (q[0] * r[1] - q[1] * r[0]);
            rec[3] = q[3] * r[3] - (q[0] * r[0] + q[1] * r[1] + q[2] * r[2]);

            // The scale (floats 4 to 6) is multiplied, the translation (8 to 10) added.
            for (unsigned k = 0; k < 3; ++k) {
                rec[4 + k] *= m.scale[k];
                rec[8 + k] += m.trans[k];
            }
        }
#else
        (void)moby;
#endif
    });
}

gaddr openrac_game_text(int id) {
    return c_boundary::call("openrac_game_text", 0, [&]() -> gaddr {
#ifdef OPENRAC_FRONTEND
        // Only the window has the port's texts; 0 is none.
        if (g_window) {
            return frontend::text(id);
        }
#endif
        (void)id;
        return 0;
    });
}

gaddr openrac_game_mod_text(uint32_t kind, uint32_t key) {
    return c_boundary::call("openrac_game_mod_text", 0, [&]() -> gaddr {
        return mods::text(kind, key);
    });
}

namespace {

// TEXT into the game's memory at OUT, cut to SIZE bytes with its end.
void put_option_text(const std::string& text, char* out, int size) {
    // No buffer, or no room, gets nothing.
    if (out != nullptr && size > 0) {
        std::snprintf(out, static_cast<std::size_t>(size), "%s", text.c_str());
    }
}

}  // namespace

int openrac_game_option_rows(void) {
    return c_boundary::call("openrac_game_option_rows", 0, [&]() -> int {
#ifdef OPENRAC_FRONTEND
        // Only the window has the options page.
        if (g_window) {
            return frontend::options_menu::page_rows();
        }
#endif
        return 0;
    });
}

void openrac_game_option_row_text(int row, char* label, char* value, int size) {
    c_boundary::call("openrac_game_option_row_text", [&] {
        put_option_text("", label, size);
        put_option_text("", value, size);
#ifdef OPENRAC_FRONTEND
        // A row of the page, in a window, gets its text; any other stays empty.
        if (g_window && row >= 0 && row < frontend::options_menu::page_rows()) {
            put_option_text(
                frontend::options_menu::shown(frontend::options_menu::page_label(row)), label, size
            );
            put_option_text(
                frontend::options_menu::shown(frontend::options_menu::page_value(row)), value, size
            );
        }
#endif
        (void)row;
    });
}

void openrac_game_option_step(int row, int by) {
    c_boundary::call("openrac_game_option_step", [&] {
#ifdef OPENRAC_FRONTEND
        // Only a row of the page, in a window, is stepped.
        if (g_window && row >= 0 && row < frontend::options_menu::page_rows()) {
            frontend::options_menu::page_step(row, by);
        }
#endif
        (void)row;
        (void)by;
    });
}

void openrac_game_option_word(const char* english, char* out, int size) {
    c_boundary::call("openrac_game_option_word", [&] {
#ifdef OPENRAC_FRONTEND
        // The window gives the word in the menu's language; without one it stays English.
        if (g_window) {
            put_option_text(frontend::options_menu::shown(english), out, size);
            return;
        }
#endif
        put_option_text(english, out, size);
    });
}

int openrac_game_pad_through_mods(int port, uint16_t* buttons, uint8_t analog[4]) {
    return c_boundary::call("openrac_game_pad_through_mods", 0, [&]() -> int {
        const int connected = openrac_game_pad(port, buttons, analog);

        // The pad goes through a report only when a mod reads it: 18 bytes, as report_from builds.
        if (openrac_game_pad_report_hook != nullptr) {
            uint8_t report[18];
            report_from(*buttons, analog, report);
            openrac_game_pad_report_hook(port, report, 18);
            openrac_game_pad_after_mods(port, report, 18);
            *buttons = static_cast<uint16_t>(report[0] | (report[1] << 8));
            std::memcpy(analog, report + 2, 4);
        }

        return connected;
    });
}

void openrac_game_pad_after_mods(int port, uint8_t* report, int size) {
    c_boundary::call("openrac_game_pad_after_mods", [&] {
#ifdef OPENRAC_FRONTEND
        // Only the window skips and has menus, and the report needs its two button bytes.
        if (g_window && size >= 2) {
            uint16_t buttons = static_cast<uint16_t>(report[0] | (report[1] << 8));
            const uint16_t before = buttons;
            frontend::skip_after_mods(port, buttons);
            const uint16_t skipped = buttons;
            frontend::menus_after_mods(port, buttons);
            frontend::debug_overlay::ping_controls(port, buttons, size >= 4 ? report + 2 : nullptr);
            report[0] = static_cast<uint8_t>(buttons);
            report[1] = static_cast<uint8_t>(buttons >> 8);

            // What the skip pressed is pressed hard, as the pad library gives a pressed button;
            // what a menu took is let go.
            press_after_mods(report, size, before, skipped, buttons);

            // A keyboard mod can have changed the report since the frontend read the pad.
            if (frontend::debug_overlay::chat_captures(port)) {
                report[0] = report[1] = 0xFF;
                std::fill(report + 2, report + std::min(size, 6), 128);

                if (size > 6) {
                    std::fill(report + 6, report + size, 0);
                }
            }
        }
#endif
        (void)port;
        (void)report;
        (void)size;
    });
}

void openrac_game_text_input(int on) {
    c_boundary::call("openrac_game_text_input", [&] {
#ifdef OPENRAC_FRONTEND
        // Only the window has a keyboard.
        if (g_window) {
            frontend::set_typing(on != 0);
        }
#endif
        (void)on;
    });
}

int openrac_game_text_take(uint32_t* codes, int max) {
    int taken = 0;

    c_boundary::call("openrac_game_text_take", [&] {
#ifdef OPENRAC_FRONTEND
        // Only the window has a keyboard.
        if (g_window && codes != nullptr && max > 0) {
            taken = frontend::take_typed(codes, max);
        }
#endif
        (void)codes;
        (void)max;
    });

    return taken;
}

void openrac_game_set_motors(int port, int small_motor, int large_motor) {
    c_boundary::call("openrac_game_set_motors", [&] {
#ifdef OPENRAC_FRONTEND
        // Only the window drives a pad's motors; the large one's speed is 0 to 255.
        if (g_window) {
            frontend::set_motors(
                port, small_motor != 0, static_cast<std::uint8_t>(std::clamp(large_motor, 0, 255))
            );
        }
#endif
        (void)port;
        (void)small_motor;
        (void)large_motor;
    });
}

void openrac_game_multiplayer_menu(void) {
    c_boundary::call("openrac_game_multiplayer_menu", [&] {
#ifdef OPENRAC_FRONTEND
        // Only the window has menus.
        if (g_window) {
            frontend::debug_overlay::open_multiplayer_menu();
        }
#endif
    });
}

void openrac_game_local_players(int count) {
    c_boundary::call("openrac_game_local_players", [&] {
#ifdef OPENRAC_FRONTEND
        // Only the window has controllers to share out.
        if (g_window) {
            frontend::set_local_players(count);
        }
#endif
        (void)count;
    });
}

int openrac_game_player_input(int port, char* name, int size) {
    // The name is empty even when the window's answer stops at an exception.
    put_option_text("", name, size);

    return c_boundary::call("openrac_game_player_input", 0, [&]() -> int {
#ifdef OPENRAC_FRONTEND
        // Only the window has players with something to play on.
        if (g_window) {
            std::string controller;
            const int input = frontend::player_input(port, controller);

            put_option_text(controller, name, size);
            return input;
        }
#endif
        (void)port;
        (void)name;
        (void)size;
        return 0;
    });
}

int openrac_game_pad(int port, uint16_t* buttons, uint8_t analog[4]) {
    return c_boundary::call("openrac_game_pad", 0, [&]() -> int {
        // A copy with no player is played by its own host code (openrac/game_copy.h).
        if (openrac_game_driven_pad != nullptr) {
            return openrac_game_driven_pad(port, buttons, analog);
        }

#ifdef OPENRAC_FRONTEND
        // A window with the pad connected gives its state; anything else reads as no pad.
        if (g_window && frontend::pad(port, buttons, analog)) {
            log_pad(port, buttons, analog);
            return 1;
        }
#endif
        (void)port;
        *buttons = 0xFFFF;  // nothing pressed (active low)
        // The sticks at rest, 0x80 each.
        std::memset(analog, 0x80, 4);
        return 0;
    });
}

// ---- The frame recorder (openrac/frame.h; frontend/recorder.cpp) ----
// Without a window every call does nothing, and those that answer say the window did not draw.

#ifdef OPENRAC_FRONTEND
// One recorder call through the C-boundary wrapper, made only when the window draws.
#define OPENRAC_RECORD(name, ...)                                                                  \
    c_boundary::call(name, [&] {                                                                   \
        if (g_window) {                                                                            \
            frontend::recorder::__VA_ARGS__;                                                       \
        }                                                                                          \
    })

// C++ helpers inside the file's C contract: they keep C++ linkage.
extern "C++" {
namespace {
// The whole game memory, expanded or not, as the recorder reads it.
std::span<const std::uint8_t> game_ram() {
    const auto* ram = runtime::Memory::get().base();

    return {ram, runtime::Memory::get().ram_size()};
}
}  // namespace
}  // extern "C++"
#else
#define OPENRAC_RECORD(name, ...) (void)0
#endif

void openrac_frame_begin(void) {
    OPENRAC_RECORD("openrac_frame_begin", begin());
}

void openrac_frame_end(void) {
    OPENRAC_RECORD("openrac_frame_end", end());
}

void openrac_frame_list_begin(gaddr root) {
    OPENRAC_RECORD("openrac_frame_list_begin", list_begin(openrac_frame_ram_cursor(root)));
    (void)root;
}

void openrac_frame_anchor(gaddr list_cursor) {
    OPENRAC_RECORD("openrac_frame_anchor", anchor(list_cursor));
    (void)list_cursor;
}

void openrac_frame_world(unsigned layers) {
    c_boundary::call("openrac_frame_world", [&] {
#ifdef OPENRAC_FRONTEND
        // Only the window records the world.
        if (g_window) {
            frontend::recorder::world(layers);
            // In a split-screen view: the camera its world is drawn with.
            frontend::recorder::view_camera(game_ram());
        }
#endif
        (void)layers;
    });
}

void openrac_frame_backdrop(int first, int last, int selected, float seconds) {
    OPENRAC_RECORD("openrac_frame_backdrop", backdrop(first, last, selected, seconds));
    (void)first;
    (void)last;
    (void)selected;
    (void)seconds;
}

void openrac_frame_world_mobys(void) {
    OPENRAC_RECORD("openrac_frame_world_mobys", world_mobys());
}

void openrac_frame_world_hidden(const gaddr* mobys, int count) {
    c_boundary::call("openrac_frame_world_hidden", [&] {
#ifdef OPENRAC_FRONTEND
        // Only the window draws a world to leave them out of.
        if (g_window && mobys != nullptr && count > 0) {
            frontend::world_hidden(std::span<const gaddr>(mobys, static_cast<std::size_t>(count)));
        }
#endif
        (void)mobys;
        (void)count;
    });
}

int openrac_frame_mobys(gaddr list, int count) {
    return c_boundary::call("openrac_frame_mobys", 0, [&]() -> int {
#ifdef OPENRAC_FRONTEND
        // Only the window records mobys; 0 says it did not draw them.
        if (g_window) {
            return frontend::recorder::mobys(game_ram(), list, count) ? 1 : 0;
        }
#endif
        (void)list;
        (void)count;
        return 0;
    });
}

int openrac_frame_ui_item(const openrac_game_ui_item* item) {
    return c_boundary::call("openrac_frame_ui_item", 0, [&]() -> int {
#ifdef OPENRAC_FRONTEND
        // Only the window records the item; 0 says it did not draw it.
        if (g_window && item != nullptr) {
            return frontend::recorder::ui_item(game_ram(), *item) ? 1 : 0;
        }
#endif
        (void)item;
        return 0;
    });
}

int openrac_frame_ui_quad(const struct openrac_game_ui_rect* quad) {
    return c_boundary::call("openrac_frame_ui_quad", 0, [&]() -> int {
#ifdef OPENRAC_FRONTEND
        // Only the window records the quad; 0 says it did not draw it.
        if (g_window && quad != nullptr) {
            return frontend::recorder::ui_quad(*quad) ? 1 : 0;
        }
#endif
        (void)quad;
        return 0;
    });
}

int openrac_frame_texture(const openrac_frame_texture_desc* texture) {
    return c_boundary::call("openrac_frame_texture", 0, [&]() -> int {
#ifdef OPENRAC_FRONTEND
        // Only the window records the texture; 0 says nothing draws from it.
        if (g_window && texture != nullptr) {
            return frontend::recorder::texture(game_ram(), *texture) ? 1 : 0;
        }
#endif
        (void)texture;
        return 0;
    });
}

int openrac_frame_strip(const openrac_frame_strip_desc* strip) {
    return c_boundary::call("openrac_frame_strip", 0, [&]() -> int {
#ifdef OPENRAC_FRONTEND
        // Only the window records the strip; 0 says it did not draw it.
        if (g_window && strip != nullptr) {
            return frontend::recorder::strip(game_ram(), *strip) ? 1 : 0;
        }
#endif
        (void)strip;
        return 0;
    });
}

int openrac_frame_native(void) {
    return c_boundary::call("openrac_frame_native", 0, [&]() -> int {
#ifdef OPENRAC_FRONTEND
        // Only the window draws natively; 0 says it does not.
        if (g_window) {
            return frontend::recorder::drawing() ? 1 : 0;
        }
#endif
        return 0;
    });
}

void openrac_frame_fill(const float* rect, uint32_t rgba, int blend) {
    OPENRAC_RECORD("openrac_frame_fill", fill(rect, rgba, blend));
    (void)rect;
    (void)rgba;
    (void)blend;
}

// NOLINTNEXTLINE(readability-function-size): seven parameters, the frozen C contract's signature (openrac/frame.h)
int openrac_frame_fill_depth(
    const float* rect,
    uint32_t rgba,
    int blend,
    uint32_t depth,
    int depth_bits,
    int depth_test,
    unsigned writes
) {
    return c_boundary::call("openrac_frame_fill_depth", 0, [&]() -> int {
#ifdef OPENRAC_FRONTEND
        // Only a window records it; without one the caller keeps the game's own drawing.
        if (g_window) {
            const bool drawn = frontend::recorder::fill_depth(
                rect, rgba, blend, depth, depth_bits, depth_test, writes
            );
            return drawn ? 1 : 0;
        }
#endif
        (void)rect;
        (void)rgba;
        (void)blend;
        (void)depth;
        (void)depth_bits;
        (void)depth_test;
        (void)writes;
        return 0;
    });
}

void openrac_frame_clear(uint32_t rgba, int what) {
    OPENRAC_RECORD("openrac_frame_clear", clear(rgba, what));
    (void)rgba;
    (void)what;
}

void openrac_frame_picture(uint32_t id, const float* rect, uint32_t rgba, int blend) {
    OPENRAC_RECORD("openrac_frame_picture", picture(id, rect, rgba, blend));
    (void)id;
    (void)rect;
    (void)rgba;
    (void)blend;
}

void openrac_frame_zoom(const float part[4], uint32_t rgba) {
    OPENRAC_RECORD("openrac_frame_zoom", zoom(part, rgba));
    (void)part;
    (void)rgba;
}

void openrac_frame_picture_image(
    const openrac_game_ui_image* image, const float* rect, uint32_t rgba, int blend
) {
    c_boundary::call("openrac_frame_picture_image", [&] {
#ifdef OPENRAC_FRONTEND
        // Only the window records the picture.
        if (g_window && image != nullptr) {
            frontend::recorder::picture_image(game_ram(), *image, rect, rgba, blend);
        }
#endif
        (void)image;
        (void)rect;
        (void)rgba;
        (void)blend;
    });
}

void openrac_game_image_keep(gaddr data, uint32_t bytes) {
    c_boundary::call("openrac_game_image_keep", [&] {
#ifdef OPENRAC_FRONTEND
        // Kept with or without a window yet: the game may send its images before the window opens.
        if (bytes != 0) {
            frontend::game_image_sources().keep(game_ram(), data, bytes);
        }
#endif
        (void)data;
        (void)bytes;
    });
}

void openrac_game_masked_picture(gaddr set, gaddr clear, gaddr mask, uint32_t bytes) {
    c_boundary::call("openrac_game_masked_picture", [&] {
#ifdef OPENRAC_FRONTEND
        const std::span<const std::uint8_t> ram = game_ram();
        // The mask has one bit for each byte of the pictures (assumed).
        const std::size_t mask_bytes = bytes / 8;

        // Only pictures wholly inside game memory are kept.
        if (bytes == 0 || bytes > ram.size() || set > ram.size() - bytes
            || clear > ram.size() - bytes || mask > ram.size() - mask_bytes) {
            return;
        }

        renderer::masked_pictures::add(
            ram.subspan(set, bytes), ram.subspan(clear, bytes), ram.subspan(mask, mask_bytes)
        );
#endif
        (void)set;
        (void)clear;
        (void)mask;
        (void)bytes;
    });
}

void openrac_game_images_forget(void) {
    c_boundary::call("openrac_game_images_forget", [] {
#ifdef OPENRAC_FRONTEND
        // Let go with or without a window, as openrac_game_image_keep keeps them.
        frontend::game_image_sources().clear();
#endif
    });
}

void openrac_game_program_replaced(void) {
    c_boundary::call("openrac_game_program_replaced", [] {
#ifdef OPENRAC_FRONTEND
        frontend::program_replaced(static_cast<std::uint64_t>(g_frame));
#endif
    });
}

void openrac_frame_picture_set(uint32_t id, const uint8_t* rgba, int width, int height) {
    OPENRAC_RECORD("openrac_frame_picture_set", picture_set(id, rgba, width, height));
    (void)id;
    (void)rgba;
    (void)width;
    (void)height;
}

void openrac_frame_snapshot(uint32_t id) {
    OPENRAC_RECORD("openrac_frame_snapshot", snapshot(id));
    (void)id;
}

void openrac_frame_target_begin(uint32_t id, int width, int height, uint32_t block) {
    OPENRAC_RECORD("openrac_frame_target_begin", target_begin(id, width, height, block));
    (void)id;
    (void)width;
    (void)height;
    (void)block;
}

void openrac_frame_target_end(void) {
    OPENRAC_RECORD("openrac_frame_target_end", target_end());
}

void openrac_frame_scissor(const float* rect) {
    OPENRAC_RECORD("openrac_frame_scissor", scissor(rect));
    (void)rect;
}

void openrac_frame_screen_effect(const openrac_screen_effect* effect) {
    c_boundary::call("openrac_frame_screen_effect", [&] {
#ifdef OPENRAC_FRONTEND
        // Only the window draws screen effects.
        if (g_window && effect != nullptr) {
            frontend::recorder::screen_effect(*effect);
        }
#endif
        (void)effect;
    });
}

void openrac_frame_snapshot_world(uint32_t id) {
    OPENRAC_RECORD("openrac_frame_snapshot_world", snapshot_world(id));
    (void)id;
}

void openrac_frame_world_shrubs(void) {
    OPENRAC_RECORD("openrac_frame_world_shrubs", placement(renderer::FrameOp::WorldShrubs, 0, 0));
}

void openrac_frame_effect_parent(uint32_t attachment) {
    OPENRAC_RECORD(
        "openrac_frame_effect_parent", placement(renderer::FrameOp::EffectParent, attachment, 0)
    );
    (void)attachment;
}

void openrac_frame_effect_parent_position(uint32_t attachment) {
    OPENRAC_RECORD(
        "openrac_frame_effect_parent_position",
        placement(renderer::FrameOp::EffectParent, attachment, 1)
    );
    (void)attachment;
}

void openrac_frame_water_surface(uint32_t surface) {
    OPENRAC_RECORD(
        "openrac_frame_water_surface", placement(renderer::FrameOp::WaterSurface, surface, 0)
    );
    (void)surface;
}

void openrac_frame_water_motion(const openrac_frame_water_motion_desc* motion) {
    // Nothing given, nothing moves.
    if (motion != nullptr) {
        OPENRAC_RECORD("openrac_frame_water_motion", water_motion(*motion));
    }
}

void openrac_frame_hud_side(int side, unsigned how) {
    OPENRAC_RECORD(
        "openrac_frame_hud_side",
        placement(renderer::FrameOp::HudSide, static_cast<std::uint32_t>(side), how)
    );
    (void)side;
    (void)how;
}

void openrac_frame_wide(int on) {
    OPENRAC_RECORD("openrac_frame_wide", placement(renderer::FrameOp::Wide, on != 0 ? 1u : 0u, 0));
    (void)on;
}

void openrac_frame_unclipped(int on) {
    OPENRAC_RECORD(
        "openrac_frame_unclipped", placement(renderer::FrameOp::Unclipped, on != 0 ? 1u : 0u, 0)
    );
    (void)on;
}

void openrac_frame_picture_band(int on) {
    OPENRAC_RECORD(
        "openrac_frame_picture_band",
        placement(renderer::FrameOp::PictureBand, on != 0 ? 1u : 0u, 0)
    );
    (void)on;
}

void openrac_frame_last_frame(void) {
    OPENRAC_RECORD("openrac_frame_last_frame", placement(renderer::FrameOp::LastFrame, 0, 0));
}

void openrac_frame_screen(float width, float height) {
    OPENRAC_RECORD("openrac_frame_screen", screen(width, height));
    (void)width;
    (void)height;
}

void openrac_frame_view_begin(int view, const openrac_frame_viewport* rect) {
    c_boundary::call("openrac_frame_view_begin", [&] {
#ifdef OPENRAC_FRONTEND
        static_assert(OPENRAC_FRAME_VIEWS == renderer::kFrameViews);

        // Only the window records split-screen views.
        if (g_window && rect != nullptr) {
            frontend::recorder::view_begin(view, *rect);
        }
#endif
        (void)view;
        (void)rect;
    });
}

void openrac_frame_view_end(void) {
    OPENRAC_RECORD("openrac_frame_view_end", view_end());
}

#undef OPENRAC_RECORD

}  // extern "C"

}  // namespace openrac::program
