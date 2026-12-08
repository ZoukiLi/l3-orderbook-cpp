#pragma once
#include <cstddef>
#include <memory>
#include <memory_resource>
#include <new>
#include <type_traits>

namespace util {

// One serialized market owns this fixed-capacity slab. Ordered batch handoff
// may move it to another thread. All live objects must be destroyed by its books.
template<class T>
class LaneSlotPool {
    static_assert(std::is_nothrow_default_constructible_v<T>);
    static_assert(std::is_nothrow_destructible_v<T>);
    union Slot {
        T object;
        Slot* next;
        Slot() noexcept {}   // An untouched slot has no active member.
        ~Slot() noexcept {}
    };
    const std::size_t capacity_;
    std::unique_ptr<Slot[]> slots_;
    std::size_t used_{};
    Slot* free_{};
public:
    explicit LaneSlotPool(std::size_t capacity)
        : capacity_(capacity), slots_(new Slot[capacity]) {}
    LaneSlotPool(const LaneSlotPool&) = delete;
    LaneSlotPool& operator=(const LaneSlotPool&) = delete;

    T* create() {
        Slot* slot = free_;
        if (slot) {
            free_ = slot->next;
        } else {
            if (used_ == capacity_) throw std::bad_alloc();
            slot = &slots_[used_++];
        }
        return std::construct_at(&slot->object);
    }

    void destroy(T* object) noexcept {
        // A union and its active member are pointer-interconvertible.
        Slot* slot = reinterpret_cast<Slot*>(object);
        std::destroy_at(object);
        std::construct_at(&slot->next, free_);
        free_ = slot;
    }

    auto* resource() const noexcept { return std::pmr::get_default_resource(); }
};

} // namespace util
