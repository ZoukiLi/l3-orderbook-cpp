#pragma once

#include "detail/atomic_memcpy.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace util {

// 固定容量的单写多读多播环。覆盖旧消息时不等读者；逻辑序号在队列寿命内不绕回。
template <class T, std::size_t Capacity>
class SpmcBroadcastQueue {
    static_assert(Capacity > 0 && std::atomic<std::uint64_t>::is_always_lock_free);

public:
    enum class Status { empty, message, overrun };
    struct ReadResult {
        Status status;
        std::uint64_t missed = 0;
    };

    // 每个 Reader 由一个消费者使用。队列必须比所有 Reader 活得久。
    class Reader {
        friend class SpmcBroadcastQueue;
        Reader(const SpmcBroadcastQueue& queue, std::uint64_t next) noexcept
            : queue_(queue), next_(next) {}
        const SpmcBroadcastQueue& queue_;
        std::uint64_t next_;

    public:
        [[nodiscard]] ReadResult try_read(T& out) noexcept {
            const auto published = queue_.published_.load(std::memory_order_acquire);
            if (next_ >= published) return {Status::empty};

            // 先复制到本地，再检查写者是否已开始复用这一格。业务只会看到校验过的副本。
            const auto value = detail::copy_from_atomic<T>(queue_.slots_[next_ % Capacity]);
            const auto pending = queue_.pending_.load(std::memory_order_relaxed);
            if (pending - next_ > Capacity) {
                const auto oldest = pending - Capacity;
                const auto missed = oldest - next_;
                next_ = oldest;
                return {Status::overrun, missed};
            }
            out = value;
            ++next_;
            return {Status::message};
        }
    };

    // 订阅从此时的发布尾开始，只看此后发布的消息。
    [[nodiscard]] Reader subscribe() const & noexcept {
        return Reader(*this, published_.load(std::memory_order_acquire));
    }
    Reader subscribe() const && = delete;

    void publish(const T& value) noexcept {
        const auto index = published_.load(std::memory_order_relaxed);
        // 两个位置都由写者推进。pending 提前公告覆盖，published 在整条消息写好后发布。
        pending_.store(index + 1, std::memory_order_relaxed);
        detail::copy_to_atomic(slots_[index % Capacity], value);
        published_.store(index + 1, std::memory_order_release);
    }

private:
    std::atomic<std::uint64_t> pending_{0};
    std::atomic<std::uint64_t> published_{0};
    std::array<detail::AtomicWords<T>, Capacity> slots_{};
};

}  // namespace util
