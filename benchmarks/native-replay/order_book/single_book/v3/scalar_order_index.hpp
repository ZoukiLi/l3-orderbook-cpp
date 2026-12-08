#pragma once
#include "../../types.hpp"
#include <bit>
#include <cstddef>
#include <stdexcept>
#include <utility>
#include <vector>

namespace itch::book::v3 {
inline constexpr std::uint64_t hash_multiplier = 0x9e3779b97f4a7c15ULL;
template<class Node>
class ScalarOrderIndex {
    using Entry = std::pair<OrderId, Node*>;
    std::vector<Entry> slots_;
    std::size_t mask_, size_{};
    unsigned shift_;

    explicit ScalarOrderIndex(std::size_t n)
        : slots_(n), mask_(n - 1),
          shift_(64 - std::countr_zero(n)) {}
    std::size_t home(OrderId id) const { return (id * hash_multiplier) >> shift_; }
    std::size_t locate(OrderId id) const {
        auto i = home(id);
        while (slots_[i].second && slots_[i].first != id) i = (i + 1) & mask_;
        return i;
    }
    void put(std::size_t i, Entry value) { slots_[i] = value; }
    void grow() {
        if (slots_.size() > slots_.max_size() / 2) throw std::length_error("order index capacity");
        ScalarOrderIndex next(slots_.size() * 2);
        for (auto entry : slots_)
            if (entry.second) next.put(next.locate(entry.first), entry);
        next.size_ = size_;
        *this = std::move(next);
    }
public:
    using iterator = Entry*;
    ScalarOrderIndex() : ScalarOrderIndex(64) {}
    void prefetch(OrderId id) const { __builtin_prefetch(&slots_[home(id)], 0, 1); }
    std::size_t size() const { return size_; }
    iterator end() { return slots_.data() + slots_.size(); }
    const Entry* end() const { return slots_.data() + slots_.size(); }
    iterator find(OrderId id) {
        auto& slot = slots_[locate(id)];
        return slot.second ? &slot : end();
    }
    const Entry* find(OrderId id) const {
        const auto& slot = slots_[locate(id)];
        return slot.second ? &slot : end();
    }
    std::pair<iterator, bool> try_emplace(OrderId id, Node* value) {
        if (size_ + 1 > slots_.size() / 2) grow();
        const auto i = locate(id);
        if (slots_[i].second) return {&slots_[i], false};
        // OrderBook::add reserves an entry before allocating its node. It either
        // publishes the real pointer or erases this slot before returning.
        static Node placeholder{};
        put(i, {id, value ? value : &placeholder});
        ++size_;
        return {&slots_[i], true};
    }
    void erase(iterator position) {
        auto hole = static_cast<std::size_t>(position - slots_.data());
        for (auto next = (hole + 1) & mask_; slots_[next].second; next = (next + 1) & mask_) {
            const auto start = home(slots_[next].first);
            if (((next - start) & mask_) >= ((next - hole) & mask_)) {
                put(hole, slots_[next]);
                hole = next;
            }
        }
        put(hole, {});
        --size_;
    }
    void erase(OrderId id) {
        auto it = find(id);
        if (it != end()) erase(it);
    }
    template<class Visit> void visit_nodes(Visit visit) const {
        for (const auto& slot : slots_) if (slot.second) visit(slot.second);
    }
};
} // namespace itch::book::v3
