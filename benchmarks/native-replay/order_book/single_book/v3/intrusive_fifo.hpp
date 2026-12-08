#pragma once
#include <memory_resource>
#include <utility>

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

} // namespace itch::book::v3
