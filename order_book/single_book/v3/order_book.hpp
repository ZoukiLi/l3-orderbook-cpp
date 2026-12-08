#pragma once
#include "fifo.hpp"
#include "node_pool.hpp"
#include "price_window.hpp"
#include <absl/container/flat_hash_map.h>

namespace itch::book::v3 {

// v3 采用侵入式 FIFO，v3.1 只替换下列队列策略；索引、分配器、窗口和改簿代码共用。
template<template<class> class Fifo = Intrusive>
class OrderBook {
    struct Node;
    using Queue = Fifo<Node>;
    struct PriceLevel {
        std::uint64_t shares{};
        Queue fifo;
        explicit PriceLevel(std::pmr::memory_resource* r) : fifo(r) {}
        void swap(PriceLevel& other) noexcept {
            fifo.swap(other.fifo);
            std::swap(shares, other.shares);
        }
    };
    struct Node {
        Order order;
        [[no_unique_address]] typename Queue::Hook hook{};
    };
    using Index = absl::flat_hash_map<OrderId, Node*>;
public:
    using NodeStorage = NodePool<Node>;
private:
    std::unique_ptr<NodeStorage> owned_; // 单独建簿时自持；市场回放借用同一个池。
    NodeStorage& nodes_;
    typename Queue::State links_;
    PriceWindow<PriceLevel> bids_, asks_;
    Index ids_;
    std::uint64_t arrival_{};
    auto& side(char s) { return s == 'B' ? bids_ : asks_; }
    const auto& side(char s) const { return s == 'B' ? bids_ : asks_; }
    auto lookup(OrderId id) {
        auto it = ids_.find(id);
        if (it == ids_.end()) throw std::out_of_range("unknown order");
        return it;
    }
    PriceLevel* prepare(char s, Price p, Node* n) {
        auto& prices = side(s);
        auto* dest = &prices.obtain(p);
        try { dest->fifo.prepare(n, links_); }
        catch (...) { if (!dest->shares) prices.release(p); throw; }
        return dest;
    }
    void append(Node* n, PriceLevel* dest, OrderId id, char s, Price p, std::uint32_t qty) {
        n->order = {id, s, p, qty, arrival_++};
        dest->fifo.append(n, links_);
        dest->shares += qty;
    }
    void detach(Node* n, PriceLevel* keep = nullptr) {
        auto& prices = side(n->order.side);
        auto* l = &prices.live(n->order.price);
        l->fifo.unlink(n, links_);
        l->shares -= n->order.shares;
        if (!l->shares && l != keep) prices.release(n->order.price);
    }
    void remove(typename Index::iterator it) {
        Node* n = it->second;
        detach(n);
        ids_.erase(it);
        nodes_.destroy(n);
    }

public:
    explicit OrderBook(std::pmr::memory_resource& r, unsigned width = 1024)
        : owned_(std::make_unique<NodeStorage>(&r)), nodes_(*owned_), links_(&r),
          bids_(true, width, r), asks_(false, width, r) {}
    explicit OrderBook(NodeStorage& pool, unsigned width = 1024)
        : nodes_(pool), links_(pool.resource()), bids_(true, width, *pool.resource()),
          asks_(false, width, *pool.resource()) {}
    OrderBook(const OrderBook&) = delete;
    ~OrderBook() { for (auto e : ids_) nodes_.destroy(e.second); }

    void add(OrderId id, char s, Price p, std::uint32_t qty) {
        if ((s != 'B' && s != 'S') || !qty) throw std::invalid_argument("invalid add");
        auto [it, inserted] = ids_.try_emplace(id, nullptr);
        if (!inserted) throw std::runtime_error("duplicate order");
        Node* n = nullptr;
        try {
            n = nodes_.create();
            auto* dest = prepare(s, p, n);
            append(n, dest, id, s, p, qty);
            it->second = n;
        } catch (...) {
            if (n) nodes_.destroy(n);
            ids_.erase(it);
            throw;
        }
    }
    Reduction reduce(OrderId id, std::uint32_t qty) {
        auto it = lookup(id);
        Node* n = it->second;
        if (!qty || qty > n->order.shares) throw std::runtime_error("bad reduction");
        Reduction result{n->order.side, n->order.price, n->order.shares - qty};
        if (!result.remaining) remove(it);
        else { n->order.shares = result.remaining; side(n->order.side).live(n->order.price).shares -= qty; }
        return result;
    }
    void erase(OrderId id) { remove(lookup(id)); }
    void replace(OrderId id, OrderId next, Price p, std::uint32_t qty) {
        if (!qty) throw std::invalid_argument("empty replacement");
        Node* n = lookup(id)->second;
        auto [it, added] = ids_.try_emplace(next, n);
        if (!added) throw std::runtime_error("duplicate replacement");
        const char s = n->order.side;
        PriceLevel* dest;
        try { dest = prepare(s, p, n); }
        catch (...) { ids_.erase(it); throw; }
        detach(n, dest);
        append(n, dest, next, s, p, qty);
        ids_.erase(id);
    }
    std::size_t size() const { return ids_.size(); }
    std::optional<Order> find(OrderId id) const {
        const auto it = ids_.find(id);
        if (it == ids_.end()) return {};
        return it->second->order;
    }
    BestQuotes best() const {
        return {bids_.best(), asks_.best()};
    }
    std::uint64_t quantity(char s, Price p) const {
        auto* l = side(s).find(p);
        return l ? l->shares : 0;
    }
    std::vector<Order> orders_at(char s, Price p) const {
        std::vector<Order> out;
        if (auto* l = side(s).find(p))
            l->fifo.visit(links_, [&](Node* n) { out.push_back(n->order); });
        return out;
    }
    std::vector<Level> levels(char s) const { return side(s).levels(); }
    std::size_t recenters() const { return bids_.recenters + asks_.recenters; }
};
} // namespace itch::book::v3
