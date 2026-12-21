// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

// miniaudio is used for capture, enumeration and an explicitly selected output only.
#pragma once

#include "queue.h"
#include "spatial.h"

namespace openrac::voice {

struct DeviceName {
    int key = 0;
    std::array<char, 128> label{};
};

using Names = std::array<DeviceName, 16>;

struct DeviceList {
    Names inputs{}, outputs{};
};

struct Devices {
    explicit Devices(bool null_backend = false);
    ~Devices();
    Devices(const Devices&) = delete;
    Devices& operator=(const Devices&) = delete;

    DeviceList scan();
    bool open(bool input, int key);
    void close(bool input);
    bool changed();

    void flush_playback() { flush_.store(true); }

    Samples<kRate / 5> capture;
    Samples<kBlock * 8> playback;

private:
    struct Stream {
        ma_device device{};
        std::array<ma_device_id, 16> ids{};
        Names names{};
        bool active = false;
    };

    ma_context context_{};
    Stream microphone_{}, output_{};
#ifdef __ANDROID__
    ma_device_id built_in_{};
    void android_devices(Stream& stream, bool input);
#endif
    bool initialized_ = false;
    std::atomic<bool> changed_{false}, closing_{false}, flush_{false};
    static void transfer(ma_device* device, void* output, const void* input, ma_uint32 frames);
    static void notify(const ma_device_notification* notice);
};

// A separate game process may listen but cannot capture the same user's microphone.
class CaptureLease {
public:
    CaptureLease();
    ~CaptureLease();
    CaptureLease(const CaptureLease&) = delete;
    CaptureLease& operator=(const CaptureLease&) = delete;

    bool owned() const { return owned_; }

private:
    bool owned_ = false;
#ifdef _WIN32
    void* lock_ = nullptr;
#elif !defined(__ANDROID__)
    int lock_ = -1;
#endif
};

enum class Permission {
    Pending,
    Allowed,
    Denied,
    Paused
};
Permission microphone_permission(bool request);

}  // namespace openrac::voice
