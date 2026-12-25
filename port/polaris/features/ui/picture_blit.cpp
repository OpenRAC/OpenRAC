// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The picture blit: the upload, the blit and the release of picture_blit.h.

#include "polaris/features/ui/picture_blit.h"

#include <string>

#include "common/log.h"
#include "polaris/core/frame/colour_transfer.h"

namespace openrac::renderer::ui {

void PictureBlit::draw(unsigned framebuffer, const PictureView& picture, const PictureRect& to) {
    std::string error;

    // A picture of the last one's size reuses its memory.
    if ((m_picture.width() != picture.width || m_picture.height() != picture.height)
        && !m_picture.create_colour(picture.width, picture.height, error)) {
        log::warn("a picture cannot be drawn: {}", error);
        return;
    }

    m_picture.write(picture.rgba);
    // The picture's first row is its top; a target counts rows from the bottom.
    blit_colour(
        m_picture.id(),
        framebuffer,
        {{0, 0}, {picture.width, picture.height}, {to.x, to.y + to.height}, {to.x + to.width, to.y}}
    );
}

void PictureBlit::release() {
    m_picture.release();
}

}  // namespace openrac::renderer::ui
