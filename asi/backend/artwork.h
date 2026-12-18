// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
namespace radio {
// Only the latest track can publish. Downloads never block transport or audio.
class Artwork {
    std::mutex mutex_;
    std::condition_variable wake_;
    std::atomic<bool> stop_{};
    std::atomic<uint64_t> generation_{};
    std::string key_, url_;
    bool pending_{};
    uint64_t revision_{};
    std::vector<unsigned char> bytes_;
    std::thread worker_;
    void run() noexcept;
public:
    static constexpr size_t maxBytes=4*1024*1024;
    Artwork();
    ~Artwork();
    void request(const std::string& track, const std::string& url);
    uint64_t revision();
    size_t copy(uint64_t revision, unsigned char *out, size_t capacity);
};
}
