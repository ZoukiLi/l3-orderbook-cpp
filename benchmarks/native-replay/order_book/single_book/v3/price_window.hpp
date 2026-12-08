#pragma once
#include "../../types.hpp"
#include <algorithm>
#include <array>
#include <memory>
#include <utility>
#include <bit>
#include <map>
#include <memory_resource>
#include <stdexcept>
#include <vector>

namespace itch::book::v3 {

// 每个格子直接存档总量与 FIFO。订单只记原价，移动窗口不会留下悬空的档头指针。
template<class LevelData>
class PriceWindow {
    using Index = std::uint32_t;
    bool bid_;
    Index width_, base_{};
    static constexpr unsigned page_size = 16;
    struct Page {
        std::array<LevelData,page_size> levels;
        template<std::size_t... I>
        Page(std::pmr::memory_resource* r, std::index_sequence<I...>)
            : levels{(static_cast<void>(I), LevelData(r))...} {}
    };
    std::vector<std::unique_ptr<Page>> pages_;
    LevelData& slot(Index i) { return pages_[i/page_size]->levels[i%page_size]; }
    const LevelData& slot(Index i) const { return pages_[i/page_size]->levels[i%page_size]; }
    void ensure_page(Index i) {
        auto& page = pages_[i/page_size];
        if (!page) page = std::make_unique<Page>(resource_,std::make_index_sequence<page_size>{});
    }
    std::uint64_t groups_{};
    std::vector<std::uint64_t> words_;
    std::map<Price, LevelData> overflow_;
    std::pmr::memory_resource* resource_;

    static bool on_grid(Price p) { return p < 10000 || p % 100 == 0; }
    static Index tick(Price p) { return p < 10000 ? p : 10000 + (p - 10000) / 100; }
    static Price price(Index i) {
        const std::uint64_t p = i < 10000 ? i : 10000 + std::uint64_t(i - 10000) * 100;
        return static_cast<Price>(std::min<std::uint64_t>(p, UINT32_MAX));
    }
    bool inside(Price p) const {
        return !pages_.empty() && on_grid(p) && tick(p) - base_ < width_;
    }
    bool better(Price p, Price other) const { return bid_ ? p > other : p < other; }
    void mark(Index i) {
        words_[i / 64] |= UINT64_C(1) << (i % 64);
        groups_ |= UINT64_C(1) << (i / 64);
    }
    Index extreme(std::uint64_t bits) const {
        return bid_ ? 63u - std::countl_zero(bits) : std::countr_zero(bits);
    }
    void each_active(auto visit) const {
        for (auto groups = groups_; groups; groups &= groups - 1) {
            const Index g = std::countr_zero(groups);
            for (auto bits = words_[g]; bits; bits &= bits - 1)
                visit(g * 64 + std::countr_zero(bits));
        }
    }
    void recenter(Price p) {
        if (pages_.empty()) {
            words_.resize(width_ / 64);
            pages_.resize(width_ / page_size);
        }
        const Index behind = bid_ ? width_ - width_ / 4 - 1 : width_ / 4;
        const Index new_base = tick(p) > behind ? tick(p) - behind : 0;
        // Allocate destination pages before moving levels. A failed allocation leaves the old grid valid.
        auto prepare_destination = [&](Price price_value) {
            const auto i = tick(price_value) - new_base;
            if (on_grid(price_value) && i < width_) ensure_page(i);
        };
        prepare_destination(p);
        each_active([&](Index i){prepare_destination(price(base_ + i));});
        for (auto it=overflow_.lower_bound(price(new_base)); it!=overflow_.end() &&
                it->first<=price(new_base+width_-1); ++it) prepare_destination(it->first);
        // 先预留旧活跃价档的树节点；申请失败时队列和旧位图仍完整。
        try {
            each_active([&](Index i) { overflow_.try_emplace(price(base_ + i), resource_); });
        } catch (...) {
            each_active([&](Index i) { overflow_.erase(price(base_ + i)); });
            throw;
        }
        each_active([&](Index i) {
            slot(i).swap(overflow_.find(price(base_ + i))->second);
        });
        std::fill(words_.begin(), words_.end(), UINT64_C(0));
        groups_ = 0;
        base_=new_base;
        auto it = overflow_.lower_bound(price(base_));
        const auto last = price(base_ + width_ - 1);
        while (it != overflow_.end() && it->first <= last) {
            if (!inside(it->first)) { ++it; continue; }
            const Index i = tick(it->first) - base_;
            slot(i).swap(it->second);
            mark(i);
            it = overflow_.erase(it);
        }
        ++recenters;
    }

public:
    std::size_t recenters{};
    PriceWindow(bool bid, Index width, std::pmr::memory_resource& r)
        : bid_(bid), width_(width), resource_(&r) {
        if (!std::has_single_bit(width) || width < 64 || width > 4096)
            throw std::invalid_argument("window must be a power of two in [64,4096]");
    }
    PriceWindow(const PriceWindow&) = delete;
    std::optional<Level> best() const {
        std::optional<Level> top;
        if (groups_) {
            const auto g = extreme(groups_);
            const auto i = g * 64 + extreme(words_[g]);
            top = Level{price(base_ + i), slot(i).shares};
        }
        if (!overflow_.empty()) {
            const auto& far = bid_ ? *overflow_.rbegin() : *overflow_.begin();
            if (!top || better(far.first, top->price)) top = Level{far.first, far.second.shares};
        }
        return top;
    }
    const LevelData* find(Price p) const {
        if (inside(p)) {
            const Index i=tick(p)-base_;
            if (!pages_[i/page_size]) return nullptr;
            const auto& level=slot(i);
            return level.shares ? &level : nullptr;
        }
        const auto it = overflow_.find(p);
        return it == overflow_.end() ? nullptr : &it->second;
    }
    // 已由订单号命中活单，该单原挂价必有价档。
    LevelData& live(Price p) {
        if (inside(p)) return slot(tick(p) - base_);
        return overflow_.find(p)->second;
    }
    LevelData& obtain(Price p) {
        if (!inside(p) && on_grid(p)) {
            const auto top = best();
            if (!groups_ || !inside(top->price) || better(p, top->price)) recenter(p);
        }
        if (inside(p)) {
            const Index i = tick(p) - base_;
            ensure_page(i);
            if (!slot(i).shares) mark(i);
            return slot(i);
        }
        return overflow_.try_emplace(p, resource_).first->second;
    }
    void release(Price p) {
        if (inside(p)) {
            const auto i = tick(p) - base_;
            words_[i / 64] &= ~(UINT64_C(1) << (i % 64));
            if (!words_[i / 64]) groups_ &= ~(UINT64_C(1) << (i / 64));
        } else overflow_.erase(p);
    }
    std::vector<Level> levels() const {
        std::vector<Level> out;
        each_active([&](Index i) { out.push_back({price(base_ + i), slot(i).shares}); });
        for (const auto& [p,l] : overflow_) out.push_back({p, l.shares});
        std::sort(out.begin(), out.end(), [](auto a, auto b) { return a.price < b.price; });
        return out;
    }
};
} // namespace itch::book::v3
