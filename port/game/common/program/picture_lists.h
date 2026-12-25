// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The display lists of one picture (program/vsync.cpp, openrac_game_dma_send). A list sent with no
// vertical blank waited for since the last one ends the frame at the send, as on the console the
// loops paced by the DMA alone do (the title loop never waits). A game whose frame sends several
// lists and then waits for its vertical blank says so (openrac_game_picture_spans_sends): Up Your
// Arsenal's split-screen maps send each player's view in a list of its own, then the last list with
// the other player's view and the 2D over both. No vertical blank runs at those sends (one each held
// split screen at half the game's speed): the window draws the lists together at the blank the game
// waits for, as the console's frame buffer held them all.
//
// Such a game builds its lists in two buffers by turns, so by that blank it has built a later list
// over an earlier one, or cleared it. The window copies each list as the next one is sent
// (frontend::keep_sent_list), while it is still whole.

#pragma once

#include <cstddef>

namespace openrac::program {

// The most lists one picture gathers: a game that said its picture spans sends and then stops
// waiting for vertical blanks has its picture ended at the next send. Four players' views, their
// header lists and the last list fit.
inline constexpr std::size_t kMostPictureLists = 8;

// Counts the lists sent so far in the picture the game said spans its sends.
//
// A value, copied freely. vsync's one instance is used by the game's thread only.
class PictureLists {
public:
    // The lists the game sends until its next vertical blank are one picture.
    void span_sends() { m_spans = true; }

    // A list is sent with no vertical blank since the list before it was: returns whether the
    // picture goes on (no blank runs at the send, and the list before it is to be kept for the one
    // that ends the picture). Not without the game's word, nor past kMostPictureLists.
    [[nodiscard]] bool send_within() {
        // Without the game's word each send is a picture; a full one ends here.
        if (!m_spans || m_sent >= kMostPictureLists) {
            return false;
        }

        ++m_sent;

        return true;
    }

    // The vertical blank that ends the picture; the game's word ends with it.
    void end() {
        m_sent = 0;
        m_spans = false;
    }

private:
    std::size_t m_sent = 0;  // The lists sent before the last one.
    bool m_spans = false;    // The game said this picture spans its sends.
};

}  // namespace openrac::program
