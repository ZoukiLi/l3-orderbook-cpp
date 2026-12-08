#pragma once
#include <absl/container/inlined_vector.h>
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <memory_resource>
#include <stdexcept>
#include <vector>

namespace itch::book::v3 {

// State 属于单票簿，队列属于一个活跃价档，Hook 嵌入订单节点。
// prepare 在摘掉替单的旧位置之前完成所有可能失败的申请。
struct NoState { explicit NoState(std::pmr::memory_resource*) {} };

template<class N>
struct Intrusive {
    struct Hook { N* prev{}; N* next{}; };
    using State = NoState;
    explicit Intrusive(std::pmr::memory_resource*) {}
    void swap(Intrusive& other) noexcept { std::swap(head, other.head); std::swap(tail, other.tail); }
    N* head{};
    N* tail{};
    void prepare(N*, State&) {}
    void append(N* n, State&) {
        n->hook = {tail, nullptr};
        if (tail) tail->hook.next = n; else head = n;
        tail = n;
    }
    void unlink(N* n, State&) {
        const auto [prev, next] = n->hook;
        if (prev) prev->hook.next = next; else head = next;
        if (next) next->hook.prev = prev; else tail = prev;
    }
    void visit(const State&, auto fn) const {
        for (auto* n = head; n; n = n->hook.next) fn(n);
    }
};

template<class N>
struct SmallFour {
    struct Hook {};
    using State = NoState;
    using Alloc = std::pmr::polymorphic_allocator<N*>;
    absl::InlinedVector<N*, 4, Alloc> entries;
    explicit SmallFour(std::pmr::memory_resource* r) : entries(Alloc{r}) {}
    // 两档属于同一市场，分配器相等，元素为可无异常交换的指针。
    void swap(SmallFour& other) noexcept { std::swap(entries, other.entries); }
    void prepare(N*, State&) {
        if (entries.size() == entries.capacity()) entries.reserve(entries.capacity() * 2);
    }
    void append(N* n, State&) { entries.push_back(n); }
    void unlink(N* n, State&) { entries.erase(std::find(entries.begin(), entries.end(), n)); }
    void visit(const State&, auto fn) const { for (auto* n : entries) fn(n); }
};

template<class N>
struct Tombstones {
    struct Hook { N** slot{}; };
    struct State {
        std::pmr::memory_resource* resource;
        explicit State(std::pmr::memory_resource* r) : resource(r) {}
    };
    // 空窗口可以有数千格，仅在这个价档实际有单时创建 deque。
    std::unique_ptr<std::pmr::deque<N*>> storage;
    std::size_t holes{};
    explicit Tombstones(std::pmr::memory_resource*) {}
    void swap(Tombstones& other) noexcept { storage.swap(other.storage); std::swap(holes, other.holes); }
    // 两端插删保留其他元素的地址。先放入新尾项，允许同档替单在摘旧位置后换句柄。
    void prepare(N* n, State& state) {
        if (!storage) storage = std::make_unique<std::pmr::deque<N*>>(state.resource);
        storage->push_back(n);
    }
    void append(N* n, State&) { n->hook.slot = &storage->back(); }
    void unlink(N* n, State&) {
        auto& entries = *storage;
        *n->hook.slot = nullptr;
        ++holes;
        while (!entries.empty() && !entries.front()) { entries.pop_front(); --holes; }
        while (!entries.empty() && !entries.back()) { entries.pop_back(); --holes; }
        if (entries.empty()) { storage.reset(); return; }
        if (holes < 16 || holes <= entries.size() / 2) return;
        // 原地压紧，更新所有活单的句柄。替单预留的新尾项也随之移动。
        std::size_t out = 0;
        for (N* item : entries) {
            if (!item) continue;
            entries[out] = item;
            item->hook.slot = &entries[out++];
        }
        while (entries.size() > out) entries.pop_back();
        holes = 0;
    }
    void visit(const State&, auto fn) const { if (storage) for (auto* n : *storage) if (n) fn(n); }
};

template<class N>
struct SeparateLinks {
    using Index = std::uint32_t;
    static constexpr Index none = std::numeric_limits<Index>::max();
    struct Hook { Index slot{}; };
    struct Link { N* order; Index prev, next; };
    struct State {
        std::pmr::vector<Link> links;
        Index free = none;
        explicit State(std::pmr::memory_resource* r) : links(r) {}
    };
    Index head = none, tail = none;
    explicit SeparateLinks(std::pmr::memory_resource*) {}
    void swap(SeparateLinks& other) noexcept { std::swap(head, other.head); std::swap(tail, other.tail); }
    void prepare(N*, State& s) {
        if (s.free != none || s.links.size() < s.links.capacity()) return;
        if (s.links.size() == none) throw std::length_error("link slots exhausted");
        s.links.reserve(std::min<std::size_t>(none, 2 * s.links.size() + 1));
    }
    void append(N* n, State& s) {
        Index i = s.free;
        if (i == none) {
            i = static_cast<Index>(s.links.size());
            s.links.push_back({n, tail, none});
        } else {
            s.free = s.links[i].next;
            s.links[i] = {n, tail, none};
        }
        if (tail != none) s.links[tail].next = i; else head = i;
        tail = n->hook.slot = i;
    }
    void unlink(N* n, State& s) {
        const auto i = n->hook.slot;
        auto& link = s.links[i];
        if (link.prev != none) s.links[link.prev].next = link.next; else head = link.next;
        if (link.next != none) s.links[link.next].prev = link.prev; else tail = link.prev;
        link.next = s.free;
        s.free = i;
    }
    void visit(const State& s, auto fn) const {
        for (Index i = head; i != none; i = s.links[i].next) fn(s.links[i].order);
    }
};
} // namespace itch::book::v3
