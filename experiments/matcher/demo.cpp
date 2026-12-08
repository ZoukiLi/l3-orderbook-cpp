#include "matching_engine.hpp"

#include <array>
#include <iostream>
#include <map>
#include <string_view>

using namespace matcher;

namespace {

std::string_view name(Side side) {
    if (side == Side::buy) return "BUY";
    if (side == Side::sell) return "SELL";
    return "UNKNOWN";
}

std::string_view name(ReportType type) {
    switch (type) {
        case ReportType::accepted: return "ACCEPTED";
        case ReportType::filled:   return "FILLED";
        case ReportType::canceled: return "CANCELED";
        case ReportType::rejected: return "REJECTED";
    }
    return "UNKNOWN";
}

std::string_view name(UpdateType type) {
    switch (type) {
        case UpdateType::add:    return "ADD";
        case UpdateType::modify: return "MODIFY";
        case UpdateType::cancel: return "CANCEL";
        case UpdateType::trade:  return "TRADE";
    }
    return "UNKNOWN";
}

}  // namespace

int main() {
    constexpr std::array orders{
        LimitOrder{3, 1, Side::sell, 104, 20},
        LimitOrder{3, 2, Side::sell, 104, 20},
        LimitOrder{4, 1, Side::buy,  104,  6},
    };
    MatchingEngine engine;
    MatchResult observed;
    std::map<OrderId, MarketUpdate> visible;
    for (const auto& order : orders) {
        std::cout << "NEW client=" << order.client << " coid=" << order.client_order << ' '
                  << name(order.side) << ' ' << order.qty << " @ " << order.price << '\n';
        const auto result = engine.submit(order);
        for (const auto& r : result.reports) {
            std::cout << "  OUT " << name(r.type)
                      << " client=" << r.client << " coid=" << r.client_order << " moid=" << r.market_order
                      << ' ' << name(r.side) << " price=" << r.price << " exec=" << r.executed
                      << " leaves=" << r.remaining << '\n';
            observed.reports.push_back(r);
        }
        for (const auto& m : result.updates) {
            std::cout << "  MD  " << name(m.type) << ' ' << name(m.side) << " price=" << m.price
                      << " qty=" << m.qty;
            if (m.market_order) std::cout << " moid=" << m.market_order;
            if (m.priority) std::cout << " priority=" << m.priority;
            std::cout << '\n';
            observed.updates.push_back(m);

            // 模拟独立行情消费者：只用公开事件建簿，成交打印不能再扣一次量。
            switch (m.type) {
                case UpdateType::add:    visible.emplace(m.market_order, m); break;
                case UpdateType::modify: visible.at(m.market_order).qty = m.qty; break;
                case UpdateType::cancel: visible.erase(m.market_order); break;
                case UpdateType::trade:  break;
            }
        }
    }

    // 逐字段核对 preview 里这三笔有效委托的私有回报和公开行情。
    const std::vector<ClientReport> expected_reports{
        {ReportType::accepted, 3, 1, 1, Side::sell, 104, 0, 20},
        {ReportType::accepted, 3, 2, 2, Side::sell, 104, 0, 20},
        {ReportType::accepted, 4, 1, 3, Side::buy,  104, 0,  6},
        {ReportType::filled,   4, 1, 3, Side::buy,  104, 6,  0},
        {ReportType::filled,   3, 1, 1, Side::sell, 104, 6, 14},
    };
    const std::vector<MarketUpdate> expected_updates{
        {UpdateType::add,    1, Side::sell, 104, 20, 1},
        {UpdateType::add,    2, Side::sell, 104, 20, 2},
        {UpdateType::trade,  0, Side::buy,  104,  6, 0},
        {UpdateType::modify, 1, Side::sell, 104, 14, 1},
    };
    if (observed.reports != expected_reports || observed.updates != expected_updates) {
        std::cerr << "Client reports or market updates differ from the three-order fixture\n";
        return 1;
    }

    std::map<Price, std::uint64_t> asks;
    for (const auto& [id, order] : visible) {
        if (order.side == Side::sell) asks[order.price] += order.qty;
    }
    if (visible.size() != 2 || visible.at(1).qty != 14 || visible.at(2).qty != 20 ||
        asks.empty() || asks.begin()->first != 104 || asks.begin()->second != 34) {
        std::cerr << "Unexpected book reconstructed from market updates\n";
        return 1;
    }
    const auto [price, qty] = *asks.begin();
    std::cout << "BOOK best_ask=" << price << " qty=" << qty
              << " (order 1: " << visible.at(1).qty << ", order 2: " << visible.at(2).qty << ")\n";
}
