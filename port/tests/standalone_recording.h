// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The recording a frame without a display list draws.
#pragma once

#include "polaris/core/frame/frame_record.h"

namespace openrac::test {

// Returns the recording `recorder` gives a frame whose list matched none, or null.
inline const renderer::FrameRecording* standalone_recording(
    const renderer::FrameRecorder& recorder
) {
    const auto captured = recorder.capture(0, {});

    return captured.standalone ? captured.latest : nullptr;
}

}  // namespace openrac::test
