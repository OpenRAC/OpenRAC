// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

// Single producer, single consumer. Publish only after copying a complete callback buffer.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <span>

namespace openrac::voice {

template <std::size_t Capacity>
class Samples {
public:
    std::size_t available() const {
        return written_.load(std::memory_order_acquire) - read_.load(std::memory_order_acquire);
    }

    bool push(std::span<const float> input) {
        const auto at = written_.load(std::memory_order_relaxed);
        if (input.size() > Capacity - (at - read_.load(std::memory_order_acquire))) {
            return false;
        }
        for (float sample : input) {
            values_[cursor_] = sample;
            cursor_ = (cursor_ + 1) % Capacity;
        }
        written_.store(at + input.size(), std::memory_order_release);
        return true;
    }

    std::size_t pop(std::span<float> output, bool add = false, float gain = 1) {
        const auto at = read_.load(std::memory_order_relaxed);
        const auto count = std::min(output.size(), written_.load(std::memory_order_acquire) - at);
        for (auto& sample : output.first(count)) {
            sample = (add ? sample : 0) + gain * values_[head_];
            head_ = (head_ + 1) % Capacity;
        }
        read_.store(at + count, std::memory_order_release);
        return count;
    }

    // Only the consumer may drop queued samples.
    void discard() {
        const auto count = available();
        head_ = (head_ + count) % Capacity;
        read_.fetch_add(count, std::memory_order_release);
    }

private:
    std::array<float, Capacity> values_{};
    std::atomic<std::size_t> written_{0}, read_{0};
    std::size_t cursor_ = 0, head_ = 0;
};

// Two snapshots and a single reader pin. The game skips an update if the previous read
// is still in progress. Neither thread writes a buffer the other is copying.
template <class T>
class Snapshots {
public:
    void publish(const T& value) {
        const auto next = 1 - published_.load();
        if (reading_.load() != next) {
            values_[next] = value;
            published_.store(next);
        }
    }

    T copy() {
        std::size_t slot;
        do {
            slot = published_.load();
            reading_.store(slot);
        } while (published_.load() != slot);
        T result = values_[slot];
        reading_.store(2);
        return result;
    }

private:
    std::array<T, 2> values_{};
    std::atomic<std::size_t> published_{0}, reading_{2};
};

}  // namespace openrac::voice
