#pragma once

#include <cstdint>
#include <optional>

namespace itch {
using OrderId = std::uint64_t;
using Price = std::uint32_t;  // ITCH 的整数价，单位是 0.0001 美元。

struct Order {
    OrderId id;
    char side;
    Price price;
    std::uint32_t shares;
    std::uint64_t arrival;  // 本簿的入队序号；同价替单也取得新序号。
    bool operator==(const Order&) const = default;
};

// 完全成交可能已经释放了订单节点；按值返回当次更新所需字段。
struct Reduction {
    char side;
    Price price;
    std::uint32_t remaining;
};

struct Level {
    Price price;
    std::uint64_t shares;
    bool operator==(const Level&) const = default;
};

struct BestQuotes {
    std::optional<Level> bid;
    std::optional<Level> ask;
    bool operator==(const BestQuotes&) const = default;
};
}  // namespace itch
