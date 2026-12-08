#pragma once

#include <cstddef>
#include <memory>
#include <utility>

namespace util_hand {

// 手写版按单线程使用。调用方保证 T 的构造和析构不抛异常，关池前归还所有需析构的对象。
template <class T>
class UnionMemPoolByHand {
    union Slot {
        Slot* next;
        T object;
        Slot() noexcept : next(nullptr) {}
        ~Slot() {}
    };

    Slot* slots_;
    Slot* frhd_;

public:
    explicit UnionMemPoolByHand(std::size_t cap)
        : slots_(new Slot[cap]), frhd_(nullptr) {
        for (auto i = cap; i; --i) {
            slots_[i - 1].next = frhd_;
            frhd_ = &slots_[i - 1];
        }
    }

    UnionMemPoolByHand(const UnionMemPoolByHand&) = delete;
    UnionMemPoolByHand& operator=(const UnionMemPoolByHand&) = delete;

    ~UnionMemPoolByHand() {
        delete[] slots_;
    }

    template <class... Args>
    T* allocate(Args&&... args) {
        if (!frhd_) return nullptr;
        Slot* slot = frhd_;
        frhd_ = slot->next;
        return std::construct_at(std::addressof(slot->object), std::forward<Args>(args)...);
    }

    // 空指针返回 false。调用方保证其余指针属于本池且当前仍然借出。
    bool deallocate(T* ptr) noexcept {
        if (!ptr) return false;
        Slot* slot = reinterpret_cast<Slot*>(ptr);
        std::destroy_at(ptr);
        slot->next = frhd_;
        frhd_ = slot;
        return true;
    }
};

}  // namespace util_hand
