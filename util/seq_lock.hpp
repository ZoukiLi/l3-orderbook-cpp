#pragma once

#include "detail/atomic_memcpy.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>

namespace util {

// 单写多读快照。一次读取期间版本不能绕回原值。
template <class T>
class SeqLock {
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);

public:
    explicit SeqLock(const T& initial) noexcept { detail::copy_to_atomic(data_, initial); }

    void publish(const T& value) noexcept {
        // 只有本线程修改版本。先标记奇数，全部写完后再发布偶数。
        const auto old = version_.load(std::memory_order_relaxed);
        version_.store(old + 1, std::memory_order_relaxed);
        detail::copy_to_atomic(data_, value);
        version_.store(old + 2, std::memory_order_release);
    }

    // 在写者的私有记录中组装，完成后才进入版本更新区间。
    template <class Write, class... Args>
    void publish_with(Write&& write, Args&&... args) {
        T value(std::forward<Args>(args)...);
        std::invoke(std::forward<Write>(write), value);
        publish(value);
    }

    [[nodiscard]] std::optional<T> try_read() const noexcept {
        // acquire 取得已发布的完整版本；读到奇数说明写者正在更新。
        const auto before = version_.load(std::memory_order_acquire);
        if (before % 2 != 0) return std::nullopt;
        auto value = detail::copy_from_atomic<T>(data_);
        if (version_.load(std::memory_order_relaxed) != before) return std::nullopt;
        return std::optional<T>(std::in_place, std::move_if_noexcept(value));
    }

    // 读者回调只接收复查版本成功的快照。
    template <class Read>
    [[nodiscard]] bool try_read_with(Read&& read) const {
        auto value = try_read();
        if (!value) return false;
        std::invoke(std::forward<Read>(read), std::move_if_noexcept(*value));
        return true;
    }

private:
    std::atomic<std::uint64_t> version_{0};
    detail::AtomicWords<T> data_{};
};

}  // namespace util
