#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <stdexcept>
#include <vector>

namespace itch {

using OrderId = std::uint64_t;
using Price = std::uint32_t;  // ITCH 整数价，1 表示 0.0001 美元。

struct Order {
    OrderId id;
    char side;
    Price price;
    std::uint32_t shares;
    std::uint64_t arrival;  // 加入本簿的顺序，用来列出同价订单。
};

// 扣量后发布所需的挂单信息，余量归零时也可在删单后使用。
struct Reduction {
    char side;
    Price price;
    std::uint32_t remaining;
};

struct Level {
    Price price;
    std::uint64_t shares;
};

struct BestQuotes {
    std::optional<Level> bid;
    std::optional<Level> ask;
};

// 单写者参考簿：按 ID 查订单，按方向和价格查价档。
class ReferenceBook {
    struct PriceLevel {
        std::uint64_t shares = 0;
        std::map<std::uint64_t, OrderId> by_arrival;  // 只保存本档的订单，按到达顺序排列。
    };

    using Orders = std::map<OrderId, Order>;
    Orders orders_;
    std::map<Price, PriceLevel> bids_, asks_;  // 两侧均按价格升序；最高买价在尾，最低卖价在头。
    std::uint64_t arrival_ = 0;

    // 成交、部分撤量和整单删除都走这里。单归零才摘单，档归零才删档。
    Reduction deduct(Orders::iterator it, std::uint32_t shares) {
        auto& order = it->second;
        auto& levels = order.side == 'B' ? bids_ : asks_;
        const auto level = levels.find(order.price);
        level->second.shares -= shares;
        order.shares -= shares;
        const Reduction result{order.side, order.price, order.shares};
        if (order.shares == 0) {
            level->second.by_arrival.erase(order.arrival);
            orders_.erase(it);
            if (level->second.shares == 0) levels.erase(level);
        }
        return result;
    }

public:
    void add(OrderId id, char side, Price price, std::uint32_t shares) {
        if ((side != 'B' && side != 'S') || shares == 0) throw std::runtime_error("invalid add");
        const auto [it, inserted] = orders_.emplace(id, Order{id, side, price, shares, arrival_});
        if (!inserted) throw std::runtime_error("duplicate live order");

        // 将订单追加到所属价档。新节点分配失败时，撤回本次新增。
        auto& levels = side == 'B' ? bids_ : asks_;
        try {
            auto& level = levels[price];
            level.by_arrival.emplace_hint(level.by_arrival.end(), arrival_, id);
            level.shares += shares;
        } catch (...) {
            orders_.erase(it);
            const auto level = levels.find(price);
            if (level != levels.end() && level->second.shares == 0) levels.erase(level);
            throw;
        }
        ++arrival_;
    }

    // 部分成交和部分撤量都只扣剩余量，归零才移除；整单删除直接按 ID 移除。
    Reduction reduce(OrderId id, std::uint32_t shares) {
        const auto it = orders_.find(id);
        if (it == orders_.end()) throw std::out_of_range("unknown order to reduce");
        if (shares == 0 || shares > it->second.shares) throw std::runtime_error("bad reduction");
        return deduct(it, shares);
    }

    void erase(OrderId id) {
        const auto it = orders_.find(id);
        if (it == orders_.end()) throw std::runtime_error("unknown order to delete");
        deduct(it, it->second.shares);
    }

    void replace(OrderId old_id, OrderId new_id, Price price, std::uint32_t shares) {
        const auto old = orders_.find(old_id);
        if (old == orders_.end()) throw std::out_of_range("unknown order to replace");
        add(new_id, old->second.side, price, shares);  // 先接纳新单，再撤旧单；同价也重新排队。
        deduct(old, old->second.shares);
    }

    std::size_t size() const { return orders_.size(); }

    std::optional<Order> find(OrderId id) const {
        const auto it = orders_.find(id);
        if (it == orders_.end()) return std::nullopt;
        return it->second;
    }

    std::vector<Order> orders_at(char side, Price price) const {
        std::vector<Order> result;
        if (const auto* level = find_level(side, price)) {
            result.reserve(level->by_arrival.size());
            for (const auto& [arrival, id] : level->by_arrival) result.push_back(orders_.at(id));
        }
        return result;
    }

    // 价档保存了所有存活订单的剩余量之和。未挂单的价格返回零。
    std::uint64_t quantity(char side, Price price) const {
        const auto* level = find_level(side, price);
        return level ? level->shares : 0;
    }

    // 两端都是有量的档。最后一笔撤走后，下一档自动成为该侧最优价。
    BestQuotes best() const {
        BestQuotes result;
        if (!bids_.empty()) {
            const auto& [price, level] = *bids_.rbegin();
            result.bid = Level{price, level.shares};
        }
        if (!asks_.empty()) {
            const auto& [price, level] = *asks_.begin();
            result.ask = Level{price, level.shares};
        }
        return result;
    }

private:
    const PriceLevel* find_level(char side, Price price) const {
        if (side != 'B' && side != 'S') return nullptr;
        const auto& levels = side == 'B' ? bids_ : asks_;
        const auto it = levels.find(price);
        return it == levels.end() ? nullptr : &it->second;
    }
};

}  // namespace itch
