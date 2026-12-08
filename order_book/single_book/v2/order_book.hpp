#pragma once

#include "../../types.hpp"
#include <absl/container/flat_hash_map.h>
#include <map>
#include <memory_resource>
#include <stdexcept>
#include <vector>

namespace itch::book::v2 {

class OrderBook {
    struct Node;
    struct PriceLevel {
        std::uint64_t shares = 0;
        Node* head = nullptr;
        Node* tail = nullptr;
    };
    using Levels = std::map<Price, PriceLevel>;
    struct Node {
        Order order;
        Levels::iterator level;
        Node* prev;
        Node* next;
    };
    // 分配器借用市场层的单线程池。各股票共用节点容量，价档和 ID 索引仍各自独立。
    std::pmr::polymorphic_allocator<Node> nodes_;
    using Orders = absl::flat_hash_map<OrderId, Node*, absl::Hash<OrderId>>;
    Orders ids_;
    Levels bids_, asks_;
    std::uint64_t arrival_ = 0;

    Levels& side_levels(char side) { return side == 'B' ? bids_ : asks_; }
    const PriceLevel* level_at(char side, Price price) const {
        if (side != 'B' && side != 'S') return nullptr;
        const auto& levels = side == 'B' ? bids_ : asks_;
        auto it = levels.find(price);
        return it == levels.end() ? nullptr : &it->second;
    }
    Orders::iterator lookup(OrderId id) {
        auto it = ids_.find(id);
        if (it == ids_.end()) throw std::out_of_range("unknown order");
        return it;
    }

    // 价档保存头尾，订单保存前后邻居。部分成交无需修改队列。
    static void append(Node* n) {
        auto& level = n->level->second;
        n->prev = level.tail;
        n->next = nullptr;
        if (level.tail) level.tail->next = n;
        else level.head = n;
        level.tail = n;
        level.shares += n->order.shares;
    }
    static void unlink(Node* n) {
        auto& level = n->level->second;
        if (n->prev) n->prev->next = n->next;
        else level.head = n->next;
        if (n->next) n->next->prev = n->prev;
        else level.tail = n->prev;
        level.shares -= n->order.shares;
    }
    void remove(Node* n, Orders::iterator entry) {
        unlink(n);
        if (!n->level->second.head) side_levels(n->order.side).erase(n->level);
        if (entry == ids_.end()) ids_.erase(n->order.id);
        else ids_.erase(entry);
        nodes_.delete_object(n);
    }
    Reduction deduct(Node* n, std::uint32_t shares, Orders::iterator entry) {
        auto& o = n->order;
        if (!shares || shares > o.shares) throw std::runtime_error("bad reduction");
        const Reduction result{o.side, o.price, o.shares - shares};
        if (result.remaining == 0) remove(n, entry);
        else {
            o.shares = result.remaining;
            n->level->second.shares -= shares;
        }
        return result;
    }

public:
    static constexpr auto node_bytes = sizeof(Node);
    static constexpr auto node_alignment = alignof(Node);
    explicit OrderBook(std::pmr::memory_resource& resource) : nodes_(&resource) {}
    OrderBook(const OrderBook&) = delete;
    OrderBook& operator=(const OrderBook&) = delete;
    ~OrderBook() {
        for (auto& entry : ids_) nodes_.delete_object(entry.second);
    }

    void add(OrderId id, char side, Price price, std::uint32_t shares) {
        if ((side != 'B' && side != 'S') || shares == 0) throw std::runtime_error("invalid add");
        auto [entry, inserted] = ids_.try_emplace(id, nullptr);
        if (!inserted) throw std::runtime_error("duplicate live order");
        Node* n = nullptr;
        try {
            n = nodes_.new_object<Node>();
            n->level = side_levels(side).try_emplace(price).first;
        } catch (...) {
            if (n) nodes_.delete_object(n);
            ids_.erase(entry);
            throw;
        }
        n->order = {id, side, price, shares, arrival_++};
        entry->second = n;
        append(n);
    }
    Reduction reduce(OrderId id, std::uint32_t shares) {
        auto it = lookup(id);
        return deduct(it->second, shares, it);
    }
    void erase(OrderId id) {
        auto it = lookup(id);
        remove(it->second, it);
    }

    // U 换了订单号并失去原排队位置，仍可在原节点上完成替换。
    void replace(OrderId old_id, OrderId new_id, Price price, std::uint32_t shares) {
        auto* n = lookup(old_id)->second;
        if (!shares) throw std::runtime_error("invalid replacement quantity");
        auto [entry, inserted] = ids_.try_emplace(new_id, n);
        if (!inserted) throw std::runtime_error("duplicate replacement ID");
        auto& levels = side_levels(n->order.side);
        auto destination = n->level;
        if (price != n->order.price) {
            try {
                destination = levels.try_emplace(price).first;
            } catch (...) {
                ids_.erase(entry);
                throw;
            }
        }
        unlink(n);
        if (destination != n->level && !n->level->second.head) levels.erase(n->level);
        n->level = destination;
        n->order = {new_id, n->order.side, price, shares, arrival_++};
        append(n);
        ids_.erase(old_id);
    }

    // 实验路径：ITCH 成交给出了确切 ID；只在队首 ID 相等时省去查询。
    Reduction execute_at_touch(OrderId id, std::uint32_t shares) {
        if (!bids_.empty()) {
            Node* n = bids_.rbegin()->second.head;
            if (n->order.id == id) return deduct(n, shares, ids_.end());
        }
        if (!asks_.empty()) {
            Node* n = asks_.begin()->second.head;
            if (n->order.id == id) return deduct(n, shares, ids_.end());
        }
        return reduce(id, shares);
    }
    std::size_t size() const { return ids_.size(); }
    std::optional<Order> find(OrderId id) const {
        auto it = ids_.find(id);
        if (it == ids_.end()) return std::nullopt;
        return it->second->order;
    }
    std::vector<Order> orders_at(char side, Price price) const {
        std::vector<Order> orders;
        if (auto* level = level_at(side, price))
            for (auto* n = level->head; n; n = n->next) orders.push_back(n->order);
        return orders;
    }
    std::uint64_t quantity(char side, Price price) const {
        auto* level = level_at(side, price);
        return level ? level->shares : 0;
    }
    BestQuotes best() const {
        BestQuotes result;
        if (!bids_.empty()) result.bid = Level{bids_.rbegin()->first, bids_.rbegin()->second.shares};
        if (!asks_.empty()) result.ask = Level{asks_.begin()->first, asks_.begin()->second.shares};
        return result;
    }
    std::vector<Level> levels(char side) const {
        std::vector<Level> result;
        for (const auto& [price, level] : side == 'B' ? bids_ : asks_)
            result.push_back({price, level.shares});
        return result;
    }
};
}  // namespace itch::book::v2
