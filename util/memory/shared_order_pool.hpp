#pragma once

#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace pool_lab {

// 固定 T、固定容量。每个线程显式持有一个 Local；跨线程移交对象由调用者同步。
template<class T, unsigned BatchSize = 64>
class OrderPool {
    union Slot {
        Slot* next;
        T object;
        Slot() noexcept {} // 取得地址空间时不逐槽串链，首次借出一批时再写入。
        ~Slot() noexcept {}
    };
    struct Batch {
        Slot* first{};
        std::uint32_t count{};
    };
    using Tagged = unsigned __int128;
    static_assert(std::atomic<Tagged>::is_always_lock_free, "requires native 128-bit CAS");
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    static_assert(std::is_nothrow_destructible_v<T>);

public:
    static constexpr unsigned batch_size = BatchSize;

    explicit OrderPool(std::size_t capacity)
        : capacity_(checked(capacity)), slots_(new Slot[capacity_]),
          links_(std::make_unique_for_overwrite<std::uint64_t[]>(capacity_)) {}

    // 已从连续区启用的槽位数，只在回放结束后读取。
    std::size_t carved_slots() const noexcept { return carved_.load(std::memory_order_relaxed); }

    class Local {
    public:
        explicit Local(OrderPool& pool) : pool_(pool) {}
        Local(const Local&) = delete;
        Local& operator=(const Local&) = delete;
        ~Local() { flush(); }

        // 先取手边的链，空了再取备用链。其他线程私藏的空槽不算可用容量。
        T* try_allocate() noexcept {
            if (!active_.first) [[unlikely]] {
                active_ = spare_.first ? std::exchange(spare_, {}) : pool_.take_batch();
                if (!active_.first) return nullptr;
            }
            Slot* slot = active_.first;
            active_.first = slot->next;
            --active_.count;
            return std::addressof(slot->object);
        }

        // raw 接口归还前须结束 T 的生命周期；指针须属于此池，且只归还一次。
        void release(T* object) noexcept {
            auto* slot = reinterpret_cast<Slot*>(object);
            if (active_.count == batch_size) [[unlikely]] {
                assert(!spare_.first);
                spare_ = std::exchange(active_, {});
            }
            slot->next = active_.first;
            active_.first = slot;
            ++active_.count;
            if (spare_.first && active_.count == batch_size) [[unlikely]] {
                pool_.put_batch(std::exchange(spare_, {}));
            }
        }

        template<class... Args>
        requires std::is_nothrow_constructible_v<T, Args...>
        T* try_create(Args&&... args) noexcept {
            T* p = try_allocate();
            return p ? std::construct_at(p, std::forward<Args>(args)...) : nullptr;
        }
        void destroy(T* p) noexcept {
            std::destroy_at(p);
            release(p);
        }
        void flush() noexcept {
            if (active_.first) pool_.put_batch(std::exchange(active_, {}));
            if (spare_.first) pool_.put_batch(std::exchange(spare_, {}));
        }

    private:
        OrderPool& pool_;
        Batch active_, spare_;
    };

private:
    static std::uint32_t checked(std::size_t n) {
        if (!n || n >= std::numeric_limits<std::uint32_t>::max())
            throw std::invalid_argument("capacity must be in [1, UINT32_MAX)");
        return static_cast<std::uint32_t>(n);
    }
    static Tagged updated(Tagged old, std::uint32_t index_plus_one) noexcept {
        return ((old >> 64) + 1) << 64 | index_plus_one;
    }

    // 公共栈只管理整批。批间链接独立于 union：迟到的 pop 仍可原子读取旧链接，
    // 版本号让它的 CAS 失败。批内 next 只在成功取得整批所有权后读取。
    void put_batch(Batch batch) noexcept {
        auto idx = static_cast<std::uint32_t>(batch.first - slots_.get());
        auto link = std::atomic_ref(links_[idx]);
        auto head = head_.load(std::memory_order_relaxed);
        do {
            link.store((std::uint64_t(batch.count) << 32) | static_cast<std::uint32_t>(head),
                       std::memory_order_relaxed);
        } while (!head_.compare_exchange_weak(head, updated(head, idx + 1),
                                              std::memory_order_release, std::memory_order_relaxed));
    }
    Batch take_batch() noexcept {
        auto head = head_.load(std::memory_order_acquire);
        while (auto id = static_cast<std::uint32_t>(head)) {
            auto link = std::atomic_ref(links_[id - 1]).load(std::memory_order_relaxed);
            if (head_.compare_exchange_weak(head, updated(head, static_cast<std::uint32_t>(link)),
                                            std::memory_order_acquire, std::memory_order_acquire))
                return {&slots_[id - 1], static_cast<std::uint32_t>(link >> 32)};
        }
        // 没有回收批次才从连续区切新槽；耗尽时游标不会因失败重试而溢出。
        auto begin = carved_.load(std::memory_order_relaxed);
        while (begin < capacity_) {
            auto n = capacity_ - begin < batch_size ? capacity_ - begin : batch_size;
            if (!carved_.compare_exchange_weak(begin, begin + n, std::memory_order_relaxed))
                continue;
            Slot* first = &slots_[begin];
            for (unsigned i = 0; i + 1 < n; ++i) first[i].next = &first[i + 1];
            first[n - 1].next = nullptr;
            return {first, n};
        }
        return {};
    }

    std::uint32_t capacity_;
    static_assert(BatchSize > 0 && BatchSize <= std::numeric_limits<std::uint32_t>::max() / 2);
    std::unique_ptr<Slot[]> slots_;
    std::unique_ptr<std::uint64_t[]> links_;
    alignas(64) std::atomic<Tagged> head_{0};
    alignas(64) std::atomic<std::uint32_t> carved_{0};
};
} // namespace pool_lab
