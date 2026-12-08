#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <memory>
namespace util_hand {
template <class T, std::size_t Cap>
class SpscQueue {
    static constexpr std::size_t BufferSize = Cap + 1;
    static constexpr std::size_t advance(std::size_t index) noexcept {
        return index + 1 == BufferSize ? 0 : index + 1;
    }
   
    alignas(64) std::atomic<std::size_t> write_{0};
    alignas(64) std::atomic<std::size_t> read_{0};
    alignas(64) std::array<T, BufferSize> buffer_{};

public:
    template <class... Args>
    bool try_emplace(Args&&... args) noexcept {
        const auto write = write_.load(std::memory_order::relaxed);
        const auto next = advance(write);
        const auto read = read_.load(std::memory_order::acquire);
        if (next == read) {
            return false;  // 队列已满
        }
        std::construct_at(std::addressof(buffer_[write]), std::forward<Args>(args)...);
        write_.store(next, std::memory_order::release);
        return true;
    }

    bool try_pop(T& out) noexcept {
        const auto read = read_.load(std::memory_order::relaxed);
        const auto next = advance(read);
        const auto write = write_.load(std::memory_order::acquire);
        if (read == write) {
            return false;  // 队列为空
        }
        out = std::move(buffer_[read]);
        std::destroy_at(std::addressof(buffer_[read]));
        read_.store(next, std::memory_order::release);
        return true;
    }
};
}