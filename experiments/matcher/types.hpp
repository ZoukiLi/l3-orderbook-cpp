#pragma once

#include <cstdint>
#include <vector>

namespace matcher {

using OrderId = std::uint64_t;
using Price = std::int64_t;  // 整数报价，单位由单个标的确定。
using Qty = std::uint32_t;
enum class Side { buy, sell, unknown };

struct LimitOrder {
    std::uint32_t client;
    OrderId client_order;
    Side side;
    Price price;
    Qty qty;
};

enum class ReportType { accepted, filled, canceled, rejected };
enum class RejectReason { none, invalid_side, invalid_price, invalid_qty, duplicate_order, unknown_order };
struct ClientReport {
    ReportType type;
    std::uint32_t client;
    OrderId client_order;
    OrderId market_order;
    Side side;
    Price price;
    Qty executed;
    Qty remaining;
    Qty canceled{}; // 成功撤单后 remaining 为零，此字段保存本次撤掉的量。
    RejectReason reason{};
    bool operator==(const ClientReport&) const = default;
};

enum class UpdateType { add, modify, cancel, trade };
struct MarketUpdate {
    UpdateType type;
    OrderId market_order;  // 从 1 编号，0 表示 TRADE 不指向某张挂单。
    Side side;
    Price price;
    Qty qty;   // ADD/MODIFY 为新余量，TRADE 为成交量，CANCEL 为此次移除量。
    std::uint64_t priority;  // 同价挂单的先后；TRADE 和成交清空的 CANCEL 填 0。
    bool operator==(const MarketUpdate&) const = default;
};

struct MatchResult {
    std::vector<ClientReport> reports;
    std::vector<MarketUpdate> updates;
};

}  // namespace matcher
