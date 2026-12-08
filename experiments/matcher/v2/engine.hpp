#pragma once

#include "../types.hpp"
#include "../../../util/memory/union_mem_pool_hand.hpp"

#include <algorithm>
#include <functional>
#include <iterator>
#include <map>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace matcher::v2 {

// 正常使用两个默认参数。基准可以单独切换节点分配或订单索引。
template<bool UsePool = true, bool HashIndex = true>
class Engine {
    struct Node;
    struct Level { Node* head{}; Node* tail{}; };
    using Levels = std::map<Price, Level>;
    using ClientKey = std::pair<std::uint32_t, OrderId>;
    struct KeyHash {
        std::size_t operator()(const ClientKey& key) const noexcept {
            return std::hash<OrderId>{}(key.second ^ (OrderId{key.first} * 0x9e3779b97f4a7c15ULL));
        }
    };
    struct Node {
        LimitOrder order;
        OrderId id;
        std::uint64_t priority;
        Levels::iterator level;  // 只在该档最后一个节点摘除后才删除价位。
        Node* prev;
        Node* next;
        bool from_pool;
    };
    struct NoPool { explicit NoPool(std::size_t) {} };
    using Index = std::conditional_t<HashIndex, std::unordered_map<ClientKey, Node*, KeyHash>,
                                     std::map<ClientKey, Node*>>;
    [[no_unique_address]] std::conditional_t<UsePool, util_hand::UnionMemPoolByHand<Node>, NoPool> pool_;
    Levels bids_, asks_;
    Index live_;
    OrderId next_id_ = 1;

    // 池容量是预分配预算。超过预算的挂单走堆，成交一半后也能正常挂出余量。
    Node* make_node(LimitOrder order, OrderId id, std::uint64_t priority, Levels::iterator level) {
        auto* tail = level->second.tail;
        if constexpr (UsePool) {
            if (auto* node = pool_.allocate(order, id, priority, level, tail, nullptr, true)) return node;
        }
        return new Node{order, id, priority, level, tail, nullptr, false};
    }

    void release(Node* node) noexcept {
        if constexpr (UsePool) {
            if (node->from_pool) {
                pool_.deallocate(node);
                return;
            }
        }
        delete node;
    }

    // 摘除任意位置的挂单。调用方先从 live_ 移除它，随后槽位就可以复用。
    void unlink(Node* node, Levels& levels) noexcept {
        auto& fifo = node->level->second;
        if (node->prev) node->prev->next = node->next;
        else fifo.head = node->next;
        if (node->next) node->next->prev = node->prev;
        else fifo.tail = node->prev;
        if (!fifo.head) levels.erase(node->level);
        release(node);
    }

public:
    explicit Engine(std::size_t expected_live = 1024) : pool_(expected_live) {
        if constexpr (HashIndex) live_.reserve(expected_live);
    }
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;
    ~Engine() {
        for (auto& [key, node] : live_) release(node);
    }

    // 每次覆盖调用方提供的结果。清除元素会保留两个 vector 的容量。
    void submit(LimitOrder incoming, MatchResult& out) noexcept {
        out.reports.clear();
        out.updates.clear();
        const ClientKey key{incoming.client, incoming.client_order};
        RejectReason reason{};
        if (incoming.side != Side::buy && incoming.side != Side::sell) reason = RejectReason::invalid_side;
        else if (incoming.price <= 0) reason = RejectReason::invalid_price;
        else if (incoming.qty == 0) reason = RejectReason::invalid_qty;
        else if (live_.contains(key)) reason = RejectReason::duplicate_order;
        if (reason != RejectReason::none) {
            out.reports.push_back({ReportType::rejected, incoming.client, incoming.client_order,
                                   0, incoming.side, incoming.price, 0, 0, 0, reason});
            return;
        }
        const OrderId id = next_id_++;
        out.reports.push_back({ReportType::accepted, incoming.client, incoming.client_order,
                               id, incoming.side, incoming.price, 0, incoming.qty});

        // 从对手方最优价的队首成交。部分成交仍占据原位置，全部成交才摘链。
        const bool buying = incoming.side == Side::buy;
        auto& opposite = buying ? asks_ : bids_;
        while (incoming.qty && !opposite.empty()) {
            auto best = buying ? opposite.begin() : std::prev(opposite.end());
            const Price price = best->first;
            if (buying ? price > incoming.price : price < incoming.price) break;
            Node* maker = best->second.head;
            auto& resting = maker->order;
            const Qty fill = std::min(incoming.qty, resting.qty);
            incoming.qty -= fill;
            resting.qty -= fill;
            out.reports.push_back({ReportType::filled, incoming.client, incoming.client_order,
                                   id, incoming.side, price, fill, incoming.qty});
            out.reports.push_back({ReportType::filled, resting.client, resting.client_order,
                                   maker->id, resting.side, price, fill, resting.qty});
            out.updates.push_back({UpdateType::trade, 0, incoming.side, price, fill, 0});
            if (resting.qty) {
                out.updates.push_back({UpdateType::modify, maker->id, resting.side, price,
                                       resting.qty, maker->priority});
            } else {
                out.updates.push_back({UpdateType::cancel, maker->id, resting.side, price, fill, 0});
                live_.erase({resting.client, resting.client_order});
                unlink(maker, opposite);
            }
        }

        // 余量进己方队尾，同时把客户单号关联到这个稳定地址。
        if (incoming.qty) {
            auto& own = buying ? bids_ : asks_;
            auto level = own.try_emplace(incoming.price).first;
            auto& fifo = level->second;
            const auto priority = fifo.tail ? fifo.tail->priority + 1 : 1;
            Node* node = make_node(incoming, id, priority, level);
            if (fifo.tail) fifo.tail->next = node;
            else fifo.head = node;
            fifo.tail = node;
            live_.emplace(key, node);
            out.updates.push_back({UpdateType::add, id, incoming.side, incoming.price,
                                   incoming.qty, priority});
        }
    }

    void cancel(std::uint32_t client, OrderId client_order, MatchResult& out) noexcept {
        out.reports.clear();
        out.updates.clear();
        const auto found = live_.find({client, client_order});
        if (found == live_.end()) {
            out.reports.push_back({ReportType::rejected, client, client_order, 0, Side::unknown,
                                   0, 0, 0, 0, RejectReason::unknown_order});
            return;
        }
        // 一次按客户单号查找即可读出撤量，并从该档中间直接摘下挂单。
        Node* node = found->second;
        const auto& order = node->order;
        out.reports.push_back({ReportType::canceled, client, client_order, node->id, order.side,
                               order.price, 0, 0, order.qty});
        out.updates.push_back({UpdateType::cancel, node->id, order.side, order.price, order.qty, 0});
        live_.erase(found);
        unlink(node, order.side == Side::buy ? bids_ : asks_);
    }

    [[nodiscard]] MatchResult submit(LimitOrder incoming) noexcept {
        MatchResult out;
        submit(incoming, out);
        return out;
    }
    [[nodiscard]] MatchResult cancel(std::uint32_t client, OrderId client_order) noexcept {
        MatchResult out;
        cancel(client, client_order, out);
        return out;
    }
};

}  // namespace matcher::v2
