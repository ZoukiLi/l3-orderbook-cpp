#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <functional>
#include <optional>
#include <type_traits>
#include <utility>

namespace util {

// 单生产者、单消费者。回调同步执行，其间不能重入队列的同一端。
// 销毁队列前，调用方要先停止这两侧的访问。
template <class T, std::size_t Capacity>
class SpscQueue {
    static_assert(Capacity > 0);
    static_assert(std::atomic<std::size_t>::is_always_lock_free,
                  "SpscQueue requires lock-free indices");
    static_assert(std::is_nothrow_move_constructible_v<T> && std::is_nothrow_destructible_v<T>,
                  "SpscQueue pop must be able to move and destroy T without throwing");

public:
    [[nodiscard]] bool try_write(const T& value) noexcept(std::is_nothrow_copy_constructible_v<T>) {
        return try_emplace(value);
    }

    [[nodiscard]] bool try_write(T&& value) noexcept {
        return try_emplace(std::move(value));
    }

    template <class... Args>
    [[nodiscard]] bool try_emplace(Args&&... args)
        noexcept(std::is_nothrow_constructible_v<T, Args...>) {
        return try_write_slot([&](auto& slot) { slot.emplace(std::forward<Args>(args)...); });
    }

    // 满时不构造、不调用回调。有空位时先在槽中构造，再让回调填，最后发布。
    template <class Write, class... Args>
    [[nodiscard]] bool try_write_with(Write&& write, Args&&... args) {
        return try_write_slot([&](auto& slot) {
            T& value = slot.emplace(std::forward<Args>(args)...);
            std::invoke(std::forward<Write>(write), value);
        });
    }

    [[nodiscard]] std::optional<T> try_read() noexcept {
        std::optional<T> result;
        (void)try_read_with([&](T&& value) { result.emplace(std::move(value)); });
        return result;
    }

    [[nodiscard]] std::optional<T> try_pop() noexcept { return try_read(); }

    template <class Read>
    [[nodiscard]] bool try_read_with(Read&& consume) {
        // 看到写端发布的下标后，才访问槽中的对象。
        const auto read = read_.load(std::memory_order_relaxed);
        if (read == write_.load(std::memory_order_acquire)) {
            return false;
        }

        // 回调可按 const T& 就地读，也可以接管对象。正常返回后才归还槽。
        auto& slot = slots_[read];
        std::invoke(std::forward<Read>(consume), std::move(*slot));
        slot.reset();
        read_.store(advance(read), std::memory_order_release);
        return true;
    }

private:
    template <class Fill>
    bool try_write_slot(Fill&& fill) {
        const auto write = write_.load(std::memory_order_relaxed);
        const auto next = advance(write);
        if (next == read_.load(std::memory_order_acquire)) return false;

        // 回调或构造抛出时立即清理未发布的记录，写游标留在原位。
        auto& slot = slots_[write];
        try {
            fill(slot);
        } catch (...) {
            slot.reset();
            throw;
        }
        write_.store(next, std::memory_order_release);
        return true;
    }

    // 留一格区分空和满，因此实际可用容量是 Capacity。
    static constexpr std::size_t slot_count = Capacity + 1;

    static constexpr std::size_t advance(std::size_t index) noexcept {
        return index + 1 == slot_count ? 0 : index + 1;
    }

    // 按目标机器的 64 字节缓存行隔开两个核频繁更新的下标。
    alignas(64) std::atomic<std::size_t> write_{0};
    alignas(64) std::atomic<std::size_t> read_{0};
    alignas(64) std::array<std::optional<T>, slot_count> slots_{};
};

}  // namespace util
