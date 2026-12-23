// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

// The multiplayer menu, HUD and audio output share one online voice session.
#pragma once
#include <span>

#include <SDL3/SDL_events.h>

#include "openrac/game_host.h"

namespace openrac::frontend::debug_overlay {
void install_voice();
void close_voice();
void mix_voice(std::span<float> output, float gain);
bool voice_event(const SDL_Event& event, bool talk_button);
void update_voice_hud();
void voice_menu_tick();
// Give older servers a transport status from the voice worker.
const char* voice_udp_status();
void voice_panel(bool controls);
void voice_player(const openrac_chat_member& player);
}  // namespace openrac::frontend::debug_overlay
