#pragma once

#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

namespace util {

// 单线程定容对象池。空槽用自身的存储保存下一个空槽的指针。
template <class T>
    requires std::is_nothrow_destructible_v<T>
class UnionMemPool {
    union Slot {
        Slot* next;
        T object;

        Slot() noexcept : next(nullptr) {}
        ~Slot() {}  // 活动的 T 由池在归还或关闭时析构。
    };

public:
    explicit UnionMemPool(std::size_t capacity)
        : capacity_(capacity), slots_(capacity ? std::make_unique<Slot[]>(capacity) : nullptr) {
        // 从后往前串起空闲槽，使第一次借到第 0 格。容量为 0 时链头为空。
        for (auto i = capacity_; i > 0; --i) {
            auto& slot = slots_[i - 1];
            slot.next = free_head_;
            free_head_ = &slot;
        }
    }

    UnionMemPool(const UnionMemPool&) = delete;
    UnionMemPool& operator=(const UnionMemPool&) = delete;

    ~UnionMemPool() {
        if constexpr (!std::is_trivially_destructible_v<T>) {
            // 关池时标出空槽，剩下的是仍要析构的对象。满池时直接析构所有槽。
            std::unique_ptr<bool[]> free_slots;
            if (free_head_) {
                free_slots = std::make_unique<bool[]>(capacity_);
                for (Slot* slot = free_head_; slot; slot = slot->next) {
                    free_slots[slot - slots_.get()] = true;
                }
            }
            for (std::size_t i = 0; i < capacity_; ++i) {
                if (!free_slots || !free_slots[i]) {
                    std::destroy_at(std::addressof(slots_[i].object));
                }
            }
        }
    }

    template <class... Args>
        requires std::is_nothrow_constructible_v<T, Args...>
    [[nodiscard]] T* allocate(Args&&... args) noexcept {
        if (free_head_ == nullptr) {
            return nullptr;
        }

        // 先摘链头并读出 next；原地构造 T 后，同一块存储就属于 object。
        Slot* slot = free_head_;
        free_head_ = slot->next;
        return std::construct_at(std::addressof(slot->object), std::forward<Args>(args)...);
    }

    // 空指针返回 false。调用方保证其余指针属于本池且每次借出只归还一次。
    bool deallocate(T* object) noexcept {
        if (object == nullptr) {
            return false;
        }

        // union 与成员地址相同。析构对象后，写 next 使它成为活动成员。
        Slot* slot = reinterpret_cast<Slot*>(object);
        std::destroy_at(object);
        slot->next = free_head_;
        free_head_ = slot;
        return true;
    }

private:
    const std::size_t capacity_;
    std::unique_ptr<Slot[]> slots_;
    Slot* free_head_ = nullptr;
};

}  // namespace util
