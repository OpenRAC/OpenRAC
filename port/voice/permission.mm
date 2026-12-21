// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

// A declined request leaves playback enabled. Never touch the input until the grant is visible.
#include "device.h"

#import <AVFoundation/AVFoundation.h>

namespace openrac::voice {

Permission microphone_permission(bool request) {
    @autoreleasepool {
        const auto status = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
        if (status == AVAuthorizationStatusAuthorized) {
            return Permission::Allowed;
        }
        if (status == AVAuthorizationStatusNotDetermined) {
            static std::atomic<bool> pending{false};
            if (request && !pending.exchange(true)) {
                [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio
                                         completionHandler:^(BOOL) {
                                           pending.store(false);
                                         }];
            }
            return Permission::Pending;
        }
        return Permission::Denied;
    }
}
}  // namespace openrac::voice
