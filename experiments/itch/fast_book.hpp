#pragma once

#include "book_index.hpp"
#include "reference_book.hpp"

namespace itch::fast {

// 每本簿只有一个写者。容量、整数价格区间和最小价格步长在接入时给定；
// 正常增删改查不扩容、不分配、不加锁。外部订阅者通过发布通道取数据。
class Book {
    using Index = detail::Index;
    static constexpr Index none = detail::none;

    struct Node {
        Order order{};
        Index level = none;
        Index prev = none;
        Index next = none;  // 活跃时指向同价下一单，回收后指向下一个空槽。
    };

    Price min_price_, max_price_, tick_;
    detail::OrderIndex ids_;
    std::vector<Node> nodes_;
    detail::PriceLadder bids_, asks_;
    Index free_ = none;
    std::size_t virgin_ = 0, live_ = 0;
    std::uint64_t arrival_ = 0;

    static std::size_t level_count(Price low, Price high, Price tick) {
        if (tick == 0 || low > high) throw std::invalid_argument("invalid price range or tick");
        const std::uint64_t count = std::uint64_t(high - low) / tick + 1;
        if (count > none) throw std::length_error("price range too large for level indices");
        return static_cast<std::size_t>(count);
    }

    Index level_index(Price price) const noexcept {
        if (price < min_price_ || price > max_price_) return none;
        const auto offset = price - min_price_;
        if (tick_ == 1) return offset;
        return offset % tick_ == 0 ? offset / tick_ : none;
    }
    static void check_side(char side) {
        if (side != 'B' && side != 'S') throw std::invalid_argument("invalid order side");
    }
    Index check_level(Price price, std::uint32_t shares) const {
        const auto level = level_index(price);
        if (level == none || shares == 0) throw std::invalid_argument("invalid order price or quantity");
        return level;
    }
    detail::PriceLadder& ladder(char side) noexcept { return side == 'B' ? bids_ : asks_; }
    const detail::PriceLadder& ladder(char side) const noexcept { return side == 'B' ? bids_ : asks_; }
    Price price_at(Index level) const noexcept { return min_price_ + level * tick_; }

    // 新单追加到价档队尾。只有第一笔令档位由空转为非空。
    void append(Index slot, OrderId id, char side, Price price, std::uint32_t shares, Index index) noexcept {
        auto& node = nodes_[slot];
        auto& side_levels = ladder(side);
        auto& level = side_levels[index];
        node.order = {id, side, price, shares, arrival_++};
        node.level = index;
        node.next = none;
        node.prev = level.tail;
        if (level.tail != none) nodes_[level.tail].next = slot;
        else {
            level.head = slot;
            side_levels.opened(index);
        }
        level.tail = slot;
        level.shares += shares;
    }

    // 已经由 ID 找到节点，因此摘除中间的一单也只改两个邻居。
    void unlink(Index slot) noexcept {
        const auto& node = nodes_[slot];
        auto& side_levels = ladder(node.order.side);
        auto& level = side_levels[node.level];
        if (node.prev == none) level.head = node.next;
        else nodes_[node.prev].next = node.next;
        if (node.next == none) level.tail = node.prev;
        else nodes_[node.next].prev = node.prev;
        level.shares -= node.order.shares;
        if (level.head == none) side_levels.closed(node.level);
    }
    void remove(std::size_t bucket, Index slot) noexcept {
        unlink(slot);
        ids_.erase(bucket);
        nodes_[slot].next = free_;
        free_ = slot;
        --live_;
    }
    std::optional<Level> best_level(const detail::PriceLadder& side) const noexcept {
        const auto index = side.best();
        if (index == none) return std::nullopt;
        return Level{price_at(index), side[index].shares};
    }

public:
    Book(std::size_t capacity, Price min_price, Price max_price, Price tick)
        : min_price_(min_price), max_price_(max_price), tick_(tick), ids_(capacity), nodes_(capacity),
          bids_(level_count(min_price, max_price, tick), true), asks_(bids_.size(), false) {}

    void add(OrderId id, char side, Price price, std::uint32_t shares) {
        check_side(side);
        const auto level = check_level(price, shares);
        const auto bucket = ids_.locate(id);
        if (ids_.at(bucket) != none) throw std::invalid_argument("duplicate live order");
        if (live_ == nodes_.size()) throw std::length_error("order pool exhausted");

        // 槽位先用回收链表，用完再从尚未出借的连续区域取一个。
        Index slot = free_;
        if (slot == none) slot = static_cast<Index>(virgin_++);
        else free_ = nodes_[slot].next;
        append(slot, id, side, price, shares, level);
        ids_.put(bucket, id, slot);
        ++live_;
    }
    Reduction reduce(OrderId id, std::uint32_t shares) {
        const auto bucket = ids_.locate(id);
        const auto slot = ids_.at(bucket);
        if (slot == none) throw std::out_of_range("unknown order to reduce");
        auto& node = nodes_[slot];
        if (!shares || shares > node.order.shares) throw std::invalid_argument("bad order reduction");
        // 先取出发布字段。整单归零时 remove() 按节点原余量扣除价档总量。
        const Reduction result{node.order.side, node.order.price, node.order.shares - shares};
        if (result.remaining == 0) remove(bucket, slot);
        else {
            node.order.shares = result.remaining;
            ladder(node.order.side)[node.level].shares -= shares;
        }
        return result;
    }
    void erase(OrderId id) {
        const auto bucket = ids_.locate(id);
        const auto slot = ids_.at(bucket);
        if (slot == none) throw std::out_of_range("unknown order to delete");
        remove(bucket, slot);
    }
    void replace(OrderId old_id, OrderId new_id, Price price, std::uint32_t shares) {
        const auto level = check_level(price, shares);
        const auto old_bucket = ids_.locate(old_id);
        const auto slot = ids_.at(old_bucket);
        if (slot == none) throw std::out_of_range("unknown order to replace");
        const auto new_bucket = ids_.locate(new_id);
        if (ids_.at(new_bucket) != none) throw std::invalid_argument("duplicate replacement ID");

        // 所有验证已通过。原地复用池槽；同价替单也排去队尾。先登记新 ID，
        // 再删除旧桶，避免哈希表删除后的桶移动使刚保存的空桶下标失效。
        const auto side = nodes_[slot].order.side;
        unlink(slot);
        append(slot, new_id, side, price, shares, level);
        ids_.put(new_bucket, new_id, slot);
        ids_.erase(old_bucket);
    }

    std::size_t size() const noexcept { return live_; }
    // 查看指针仅在本写者上借用至下一次修改；跨线程传递请用发布通道。
    const Order* find_ptr(OrderId id) const noexcept {
        const auto slot = ids_.at(ids_.locate(id));
        return slot == none ? nullptr : &nodes_[slot].order;
    }
    std::optional<Order> find(OrderId id) const noexcept {
        if (const auto* order = find_ptr(id)) return *order;
        return std::nullopt;
    }
    BestQuotes best() const noexcept { return {best_level(bids_), best_level(asks_)}; }
    std::uint64_t quantity(char side, Price price) const {
        check_side(side);
        const auto level = level_index(price);
        return level == none ? 0 : ladder(side)[level].shares;
    }

    // L2 从最优价开始只遍历非空档；L3 直接顺着槽下标遍历某档 FIFO。
    // 回调同步执行，期间调用方不能修改簿，也不应留下对回调参数的引用。
    template <class Fn>
    void for_each_level(char side, std::size_t max_levels, Fn&& visit) const {
        check_side(side);
        const auto& levels = ladder(side);
        for (auto index = levels.best(); index != none && max_levels != 0; --max_levels) {
            visit(Level{price_at(index), levels[index].shares});
            if (max_levels == 1) break;
            index = levels.following(index);
        }
    }
    template <class Fn>
    void for_each_at(char side, Price price, Fn&& visit) const {
        check_side(side);
        const auto level = level_index(price);
        if (level == none) return;
        for (auto slot = ladder(side)[level].head; slot != none; slot = nodes_[slot].next)
            visit(nodes_[slot].order);
    }
};

}  // namespace itch::fast
