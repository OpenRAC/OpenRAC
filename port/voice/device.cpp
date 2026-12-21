// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "device.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <string_view>

#ifdef _WIN32
#include <windows.h>
#elif defined(__ANDROID__)
#include <charconv>
#include <jni.h>

#include <SDL3/SDL.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace openrac::voice {
namespace {
// Persist the selection by name, since device enumeration order changes after hotplug.
int key_of(std::string_view name) {
    std::uint32_t hash = 0;
    for (char c : name) {
        hash = hash * 31 + static_cast<unsigned char>(c);
    }
    return 1 + static_cast<int>(hash % 999'999);
}
}  // namespace

Devices::Devices(bool null_backend) {
    const ma_backend backend = ma_backend_null;
    initialized_ =
        ma_context_init(null_backend ? &backend : nullptr, null_backend ? 1 : 0, nullptr, &context_)
        == MA_SUCCESS;
}

Devices::~Devices() {
    close(true);
    close(false);
    if (initialized_) {
        ma_context_uninit(&context_);
    }
}

#ifdef __ANDROID__
// GameActivity supplies the platform IDs needed by AAudio. Keep the previous
// defaults if Android temporarily has no route, for instance while reconnecting.
void Devices::android_devices(Stream& stream, bool input) {
    auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    if (!env || env->PushLocalFrame(48) < 0) {
        return;
    }
    auto activity = static_cast<jobject>(SDL_GetAndroidActivity());
    auto type = activity ? env->GetObjectClass(activity) : nullptr;
    auto method = type ? env->GetMethodID(type, "voiceDevices", "(Z)[Ljava/lang/String;") : nullptr;
    auto list = method ? static_cast<jobjectArray>(
                             env->CallObjectMethod(activity, method, input ? JNI_TRUE : JNI_FALSE)
                         )
                       : nullptr;
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        list = nullptr;
    }
    if (list && env->GetArrayLength(list) >= 3) {
        const auto text = [&](jsize index) {
            auto value = static_cast<jstring>(env->GetObjectArrayElement(list, index));
            const char* chars = env->GetStringUTFChars(value, nullptr);
            std::string result = chars ? chars : "";
            if (chars) {
                env->ReleaseStringUTFChars(value, chars);
            }
            return result;
        };
        const auto id = [&](jsize index) {
            const auto raw = text(index);
            int number = 0;
            std::from_chars(raw.data(), raw.data() + raw.size(), number);
            return number;
        };
        if (input) {
            built_in_.aaudio = id(0);
        }
        stream.names = {};
        const auto count =
            std::min<jsize>(env->GetArrayLength(list) / 2, static_cast<jsize>(stream.names.size()));
        for (jsize i = 0; i < count; ++i) {
            const auto index = static_cast<std::size_t>(i);
            stream.ids[index].aaudio = id(1 + 2 * i);
            const auto label = text(2 + 2 * i);
            auto& item = stream.names[index];
            item.key = key_of(label);
            std::copy_n(
                label.begin(), std::min(item.label.size() - 1, label.size()), item.label.begin()
            );
        }
    }
    env->PopLocalFrame(nullptr);
}
#endif

DeviceList Devices::scan() {
    ma_device_info *inputs = nullptr, *outputs = nullptr;
    ma_uint32 in = 0, out = 0;
    if (!initialized_
        || ma_context_get_devices(&context_, &outputs, &out, &inputs, &in) != MA_SUCCESS) {
        return {};
    }
    const auto collect = [](Stream& stream, const ma_device_info* infos, ma_uint32 count) {
        stream.names = {};
        for (std::size_t i = 0; i < std::min<std::size_t>(count, stream.names.size()); ++i) {
            stream.ids[i] = infos[i].id;
            auto& item = stream.names[i];
            item.key = key_of(infos[i].name);
            std::copy_n(
                infos[i].name,
                std::min(item.label.size() - 1, std::strlen(infos[i].name)),
                item.label.begin()
            );
        }
    };
    collect(microphone_, inputs, in);
    collect(output_, outputs, out);
#ifdef __ANDROID__
    if (context_.backend == ma_backend_aaudio) {
        android_devices(microphone_, true);
        android_devices(output_, false);
    }
#endif
    return {microphone_.names, output_.names};
}

void Devices::transfer(ma_device* device, void* output, const void* input, ma_uint32 frames) {
    auto& devices = *static_cast<Devices*>(device->pUserData);
    if (input) {
        devices.capture.push({static_cast<const float*>(input), frames});
    }
    if (output) {
        std::span samples(static_cast<float*>(output), frames * 2);
        if (devices.flush_.exchange(false)) {
            devices.playback.discard();
        }
        const auto copied = devices.playback.pop(samples);
        std::ranges::fill(samples.subspan(copied), 0.F);
    }
}

void Devices::notify(const ma_device_notification* notice) {
    if (notice->type == ma_device_notification_type_rerouted
        || notice->type == ma_device_notification_type_interruption_ended
        || notice->type == ma_device_notification_type_stopped) {
        auto& devices = *static_cast<Devices*>(notice->pDevice->pUserData);
        if (!devices.closing_.load()) {
            devices.changed_.store(true);
        }
    }
}

bool Devices::changed() {
    return changed_.exchange(false);
}

void Devices::close(bool input) {
    auto& stream = input ? microphone_ : output_;
    if (stream.active) {
        closing_.store(true);
        ma_device_uninit(&stream.device);
        closing_.store(false);
        stream.active = false;
    }
    if (input) {
        capture.discard();
    } else {
        playback.discard();
    }
}

bool Devices::open(bool input, int key) {
    close(input);
    if (!initialized_ || (!input && !key)) {
        return false;
    }
    auto& stream = input ? microphone_ : output_;
    const ma_device_id* id = nullptr;
    if (key) {
        for (std::size_t i = 0; i < stream.names.size(); ++i) {
            if (stream.names[i].key == key) {
                id = &stream.ids[i];
                break;
            }
        }
        if (!id) {
            return false;
        }
    }
    auto config = ma_device_config_init(input ? ma_device_type_capture : ma_device_type_playback);
    config.sampleRate = kRate;
    config.periodSizeInFrames = kBlock;
    config.capture.format = config.playback.format = ma_format_f32;
    config.capture.channels = 1;
    config.playback.channels = 2;
    config.capture.pDeviceID = input ? id : nullptr;
    config.playback.pDeviceID = input ? nullptr : id;
    config.pUserData = this;
    config.dataCallback = transfer;
    config.notificationCallback = notify;
#ifdef __ANDROID__
    if (input && !key && built_in_.aaudio && context_.backend == ma_backend_aaudio) {
        config.capture.pDeviceID = &built_in_;
    }
    config.aaudio.inputPreset = ma_aaudio_input_preset_voice_communication;
    config.opensl.recordingPreset = ma_opensl_recording_preset_voice_communication;
#endif
    if (ma_device_init(&context_, &config, &stream.device) != MA_SUCCESS) {
        return false;
    }
    stream.active = true;
    if (ma_device_start(&stream.device) != MA_SUCCESS) {
        close(input);
        return false;
    }
    return true;
}

CaptureLease::CaptureLease() {
#ifdef _WIN32
    lock_ = CreateMutexW(nullptr, FALSE, L"Local\\OpenRACVoiceCapture");
    owned_ = lock_ && GetLastError() != ERROR_ALREADY_EXISTS;
#elif defined(__ANDROID__) || defined(__ENVIRONMENT_IPHONE_OS_VERSION_MIN_REQUIRED__)
    owned_ = true;  // Mobile activities have a single game process.
#else
    const auto path = "/tmp/openrac-voice-" + std::to_string(getuid()) + ".lock";
    lock_ = ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    owned_ = lock_ >= 0 && flock(lock_, LOCK_EX | LOCK_NB) == 0;
#endif
}

CaptureLease::~CaptureLease() {
#ifdef _WIN32
    if (lock_) {
        CloseHandle(lock_);
    }
#elif !defined(__ANDROID__)
    if (lock_ >= 0) {
        ::close(lock_);
    }
#endif
}

#ifndef __APPLE__
Permission microphone_permission(bool request) {
#ifdef __ANDROID__
    auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    auto activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity) {
        return Permission::Paused;
    }
    jclass type = env->GetObjectClass(activity);
    const auto method = env->GetMethodID(type, "voicePermission", "(Z)I");
    const int result =
        method ? env->CallIntMethod(activity, method, request ? JNI_TRUE : JNI_FALSE) : 2;
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
    }
    env->DeleteLocalRef(type);
    env->DeleteLocalRef(activity);
    return result == 1   ? Permission::Allowed
           : result == 0 ? Permission::Pending
           : result == 3 ? Permission::Paused
                         : Permission::Denied;
#else
    (void)request;
    return Permission::Allowed;
#endif
}
#endif
}  // namespace openrac::voice
