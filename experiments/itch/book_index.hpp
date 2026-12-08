#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>

namespace itch::fast::detail {

using Index = std::uint32_t;
inline constexpr Index none = std::numeric_limits<Index>::max();

// 连续或稀疏的交易所 ID 均可作键。实验对照中的标准哈希表也用相同混合函数。
struct OrderHash {
    std::size_t operator()(std::uint64_t id) const noexcept {
        id ^= id >> 33;
        id *= UINT64_C(0xff51afd7ed558ccd);
        id ^= id >> 33;
        return static_cast<std::size_t>(id);
    }
};

// 开放寻址：桶中直接存订单号和池下标。空位由下标标记，订单号的所有位都可使用。
class OrderIndex {
    struct Bucket {
        std::uint64_t id = 0;
        Index node = none;
    };

    static std::size_t bucket_count(std::size_t capacity) {
        if (capacity == 0 || capacity > none ||
            capacity > std::bit_floor(std::numeric_limits<std::size_t>::max()) / 2)
            throw std::invalid_argument("unsupported order capacity");
        // 替单先登记新 ID，再删除旧 ID；即使容量为 1 也始终保留空桶。
        return capacity == 1 ? 4 : std::bit_ceil(2 * capacity);
    }

    std::vector<Bucket> buckets_;
    std::size_t mask_;

    std::size_t home(std::uint64_t id) const noexcept {
        // 同一股票在全市场 ID 流中可能稀疏且低位有规律，先混合再取低位。
        return OrderHash{}(id) & mask_;
    }

public:
    explicit OrderIndex(std::size_t capacity)
        : buckets_(bucket_count(capacity)), mask_(buckets_.size() - 1) {}

    // 表最多用到一半。命中时返回该桶，未命中时返回探测到的第一个空桶。
    std::size_t locate(std::uint64_t id) const noexcept {
        auto pos = home(id);
        while (buckets_[pos].node != none && buckets_[pos].id != id)
            pos = (pos + 1) & mask_;
        return pos;
    }
    Index at(std::size_t pos) const noexcept { return buckets_[pos].node; }
    void put(std::size_t empty, std::uint64_t id, Index node) noexcept {
        buckets_[empty] = {id, node};
    }

    // 删除后只前移探测路径经过空洞的桶。后续查单仍可在第一个空桶停止，
    // 避免反复新增、撤单后积累删除标记。跨过数组末尾的距离同样按 mask 计算。
    void erase(std::size_t hole) noexcept {
        for (auto pos = (hole + 1) & mask_; buckets_[pos].node != none; pos = (pos + 1) & mask_) {
            const auto origin = home(buckets_[pos].id);
            if (((hole - origin) & mask_) < ((pos - origin) & mask_)) {
                buckets_[hole] = buckets_[pos];
                hole = pos;
            }
        }
        buckets_[hole].node = none;
    }
};

struct PriceLevel {
    std::uint64_t shares = 0;
    Index head = none;
    Index tail = none;
};

// 一个 tick 对应一个价档。两级位图分别标出非空价档和含有非空档的 64 位字。
// 买侧从高到低、卖侧从低到高找下一档；最优档缓存下来供每条行情发布。
class PriceLadder {
    std::vector<PriceLevel> levels_;
    std::vector<std::uint64_t> words_, summary_;
    bool bids_;
    Index best_ = none;
    Index active_levels_ = 0;

    static std::size_t words_for(std::size_t bits) noexcept { return (bits - 1) / 64 + 1; }
    std::uint64_t beyond(unsigned bit) const noexcept {
        const auto one = UINT64_C(1) << bit;
        return bids_ ? one - 1 : ~(one | (one - 1));
    }
    unsigned nearest_bit(std::uint64_t bits) const noexcept {
        return bids_ ? 63u - std::countl_zero(bits) : std::countr_zero(bits);
    }

public:
    PriceLadder(std::size_t count, bool bids)
        : levels_(count), words_(words_for(count)), summary_(words_for(words_.size())), bids_(bids) {}

    PriceLevel& operator[](Index index) noexcept { return levels_[index]; }
    const PriceLevel& operator[](Index index) const noexcept { return levels_[index]; }
    Index best() const noexcept { return best_; }
    std::size_t size() const noexcept { return levels_.size(); }

    Index following(Index index) const noexcept {
#if defined(ITCH_BOOK_LINEAR_BEST) && ITCH_BOOK_LINEAR_BEST
        // 消融实验：保持相同价档布局和最优价缓存，逐档检查相邻的空价位。
        if (bids_) {
            while (index != 0) {
                if (levels_[--index].head != none) return index;
            }
        } else {
            while (++index < levels_.size()) {
                if (levels_[index].head != none) return index;
            }
        }
        return none;
#else
        auto word = index / 64;
        if (const auto same = words_[word] & beyond(index % 64))
            return word * 64 + nearest_bit(same);
        auto group = word / 64;
        auto other = summary_[group] & beyond(word % 64);
        while (!other) {
            if (bids_) {
                if (group == 0) return none;
                --group;
            } else {
                if (++group >= summary_.size()) return none;
            }
            other = summary_[group];
        }
        word = group * 64 + nearest_bit(other);
        return word * 64 + nearest_bit(words_[word]);
#endif
    }

    void opened(Index index) noexcept {
        ++active_levels_;
#if !defined(ITCH_BOOK_LINEAR_BEST) || !ITCH_BOOK_LINEAR_BEST
        const auto word = index / 64;
        if (words_[word] == 0) summary_[word / 64] |= UINT64_C(1) << (word % 64);
        words_[word] |= UINT64_C(1) << (index % 64);
#endif
        if (best_ == none || (bids_ ? index > best_ : index < best_)) best_ = index;
    }
    void closed(Index index) noexcept {
#if !defined(ITCH_BOOK_LINEAR_BEST) || !ITCH_BOOK_LINEAR_BEST
        const auto word = index / 64;
        words_[word] &= ~(UINT64_C(1) << (index % 64));
        if (words_[word] == 0) summary_[word / 64] &= ~(UINT64_C(1) << (word % 64));
#endif
        // 一侧已空时直接给出空报价，两种实验实现都无需扫描整个价格区间。
        if (--active_levels_ == 0) best_ = none;
        else if (best_ == index) best_ = following(index);
    }
};

}  // namespace itch::fast::detail
