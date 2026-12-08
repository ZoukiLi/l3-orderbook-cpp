#pragma once

#include <algorithm>
#include <cassert>
#include "../types.hpp"
#include <deque>
#include <iterator>
#include <map>
#include <utility>

namespace matcher {

class MatchingEngine {
    struct RestingOrder {
        LimitOrder order;  // qty 随成交递减。
        OrderId market_order;
        std::uint64_t priority;
    };
    using Levels = std::map<Price, std::deque<RestingOrder>>;
    Levels bids_, asks_;
    // 客户单号只在该客户名下唯一。索引定位价位，档内仍然按 FIFO 存放。
    using ClientKey = std::pair<std::uint32_t, OrderId>;
    struct Location { Side side; Price price; };
    std::map<ClientKey, Location> live_;
    OrderId next_id_ = 1;

public:
    // 单线程按调用顺序收单。拒单只给申请人回报，不改变订单簿或分配市场单号。
    // 本版使用标准容器，如果内存耗尽则终止，避免带着部分成交的状态继续收单。
    void submit(LimitOrder incoming, MatchResult& result) noexcept {
        result.reports.clear();
        result.updates.clear();
        const ClientKey key{incoming.client, incoming.client_order};
        RejectReason reason = RejectReason::none;
        if (incoming.side != Side::buy && incoming.side != Side::sell) reason = RejectReason::invalid_side;
        else if (incoming.price <= 0) reason = RejectReason::invalid_price;
        else if (incoming.qty == 0) reason = RejectReason::invalid_qty;
        else if (live_.contains(key)) reason = RejectReason::duplicate_order;
        if (reason != RejectReason::none) {
            result.reports.push_back({ReportType::rejected, incoming.client, incoming.client_order,
                                      0, incoming.side, incoming.price, 0, 0, 0, reason});
            return;
        }
        const OrderId id = next_id_++;
        result.reports.push_back({ReportType::accepted, incoming.client, incoming.client_order,
                                  id, incoming.side, incoming.price, 0, incoming.qty});

        // 买单先找最低卖价，卖单先找最高买价。最优价都不合适时就停止。
        const bool buying = incoming.side == Side::buy;
        Levels& opposite = buying ? asks_ : bids_;
        while (incoming.qty > 0 && !opposite.empty()) {
            auto best = buying ? opposite.begin() : std::prev(opposite.end());
            const Price price = best->first;
            if ((buying && price > incoming.price) || (!buying && price < incoming.price)) break;

            // 同价始终取队首，以挂单价成交。部分成交的挂单保留原位置。
            auto& fifo = best->second;
            auto& maker = fifo.front();
            const Qty fill = std::min(incoming.qty, maker.order.qty);
            incoming.qty -= fill;
            maker.order.qty -= fill;
            result.reports.push_back({ReportType::filled, incoming.client, incoming.client_order,
                                      id, incoming.side, price, fill, incoming.qty});
            result.reports.push_back({ReportType::filled, maker.order.client, maker.order.client_order,
                                      maker.market_order, maker.order.side, price, fill, maker.order.qty});

            // 先公布成交，再公布被动挂单的变化。读行情的一侧只在后一条更新簿。
            result.updates.push_back({UpdateType::trade, 0, incoming.side, price, fill, 0});
            if (maker.order.qty > 0) {
                result.updates.push_back({UpdateType::modify, maker.market_order, maker.order.side,
                                          price, maker.order.qty, maker.priority});
            } else {
                result.updates.push_back({UpdateType::cancel, maker.market_order, maker.order.side,
                                          price, fill, 0});
                live_.erase({maker.order.client, maker.order.client_order});
                fifo.pop_front();
                if (fifo.empty()) opposite.erase(best);
            }
        }

        // 剩余数量以原限价排在己方队尾；全部成交的来单不会出现在挂单簿里。
        if (incoming.qty > 0) {
            auto& fifo = (buying ? bids_ : asks_)[incoming.price];
            const auto priority = fifo.empty() ? 1 : fifo.back().priority + 1;
            fifo.push_back({incoming, id, priority});
            live_.emplace(key, Location{incoming.side, incoming.price});
            result.updates.push_back({UpdateType::add, id, incoming.side, incoming.price,
                                      incoming.qty, priority});
        }
    }

    void cancel(std::uint32_t client, OrderId client_order, MatchResult& result) noexcept {
        result.reports.clear();
        result.updates.clear();
        const auto found = live_.find({client, client_order});
        if (found == live_.end()) {
            result.reports.push_back({ReportType::rejected, client, client_order, 0, Side::unknown,
                                      0, 0, 0, 0, RejectReason::unknown_order});
            return;
        }

        // 从所属价位取走整张剩余挂单，其他订单的时间优先级不变。
        const auto [side, price] = found->second;
        auto& levels = side == Side::buy ? bids_ : asks_;
        auto level = levels.find(price);
        assert(level != levels.end());
        auto& fifo = level->second;
        auto order = std::find_if(fifo.begin(), fifo.end(), [&](const RestingOrder& item) {
            return item.order.client == client && item.order.client_order == client_order;
        });
        assert(order != fifo.end());
        result.reports.push_back({ReportType::canceled, client, client_order, order->market_order,
                                  side, price, 0, 0, order->order.qty});
        result.updates.push_back({UpdateType::cancel, order->market_order, side, price, order->order.qty, 0});
        fifo.erase(order);
        if (fifo.empty()) levels.erase(level);
        live_.erase(found);
    }

    // 按值入口仍然替调用者持有结果。输出参数入口仅供复用同一缓冲的调用方。
    [[nodiscard]] MatchResult submit(LimitOrder incoming) noexcept {
        MatchResult result;
        submit(incoming, result);
        return result;
    }

    [[nodiscard]] MatchResult cancel(std::uint32_t client, OrderId client_order) noexcept {
        MatchResult result;
        cancel(client, client_order, result);
        return result;
    }
};

}  // namespace matcher
