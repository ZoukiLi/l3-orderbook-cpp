#include "util/memory/mem_pool.hpp"
#include "util/memory/union_mem_pool.hpp"
#include "util/memory/union_mem_pool_hand.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <type_traits>
#include <utility>

namespace {

struct Order {
    int id;
    int quantity;
};

// 扫描版、union 版和手写练习版共用同一组订单。
template <class Pool>
bool order_example(Pool& pool) {
    Order* first = pool.allocate(101, 5);
    Order* second = pool.allocate(102, 8);
    if (first == nullptr || second == nullptr || first == second) {
        std::cerr << "could not allocate two distinct orders\n";
        return false;
    }
    std::cout << "borrowed orders " << first->id << " and " << second->id << '\n';

    // 两格都借走后，第三次申请会告诉我们池已满。
    if (pool.allocate(103, 1) != nullptr) {
        std::cerr << "allocation succeeded in a full pool\n";
        return false;
    }
    std::cout << "pool full\n";

    // 先记下地址，再归还第一单。归还后就不再访问第一单。
    const void* first_address = first;
    if (!pool.deallocate(first)) {
        std::cerr << "could not return the first order\n";
        return false;
    }

    // 现在只有刚归还的那格可用。新订单在同一地址重新构造。
    Order* reused = pool.allocate(104, 3);
    if (reused == nullptr || static_cast<const void*>(reused) != first_address ||
        reused->id != 104 || reused->quantity != 3) {
        std::cerr << "could not reconstruct an order in the returned slot\n";
        return false;
    }
    std::cout << "order " << reused->id << " reused order 101's slot\n";

    // 归还剩下的两单。
    if (!pool.deallocate(second) || !pool.deallocate(reused)) {
        std::cerr << "could not return the remaining orders\n";
        return false;
    }
    return true;
}

// 非平凡析构、高对齐的对象，便于检查 union 切换成员时是否遗漏析构。
struct alignas(64) Tracked {
    int& live;
    explicit Tracked(int& count) noexcept : live(count) { ++live; }
    ~Tracked() { --live; }
};

// Order 的整数参数允许直接构造；复制 string 可能申请内存，由接口在编译期拒绝。
static_assert(noexcept(std::declval<util::UnionMemPool<Order>&>().allocate(101, 5)));
static_assert(!std::is_copy_constructible_v<util_hand::UnionMemPoolByHand<Order>>);
template <class Pool>
concept CanCopyStringIntoPool = requires(Pool& pool, const std::string& s) { pool.allocate(s); };
static_assert(!CanCopyStringIntoPool<util::UnionMemPool<std::string>>);

bool union_lifetime_check() {
    int live = 0;
    util::UnionMemPool<Tracked> empty(0);
    if (empty.allocate(live) != nullptr) {
        return false;
    }
    {
        util::UnionMemPool<Tracked> pool(2);
        auto* first = pool.allocate(live);
        if (!first || reinterpret_cast<std::uintptr_t>(first) % alignof(Tracked) != 0) {
            return false;
        }
        // 两个对象同时存活，空指针归还在 Debug 和 Release 都返回 false。
        auto* second = pool.allocate(live);
        if (!second || live != 2 || pool.deallocate(nullptr)) {
            return false;
        }
        // 每次借出只归还一次。先后归还两格，下次应取刚归还的第二格。
        if (!pool.deallocate(first) || !pool.deallocate(second)
            || pool.allocate(live) != second || live != 1) {
            return false;
        }
        // 留最后一个对象给池析构，离开此作用域后存活数应归零。
    }
    return live == 0;
}

bool union_shutdown_check() {
    // 分别在全占用、部分归还、全部归还时关池。空闲链表顺序可与数组顺序不同。
    constexpr int return_order[] = {1, 3, 0, 2};
    for (int returned = 0; returned <= 4; ++returned) {
        int live[4]{};
        {
            util::UnionMemPool<Tracked> pool(4);
            Tracked* objects[4]{};
            for (int i = 0; i < 4; ++i) {
                objects[i] = pool.allocate(live[i]);
                if (!objects[i]) return false;
            }
            for (int i = 0; i < returned; ++i) {
                if (!pool.deallocate(objects[return_order[i]])) return false;
            }
        }
        for (const int count : live) {
            if (count != 0) return false;
        }
    }
    return true;
}

}  // namespace

int main() {
    util::MemPool<Order> scan_pool(2);
    util::UnionMemPool<Order> union_pool(2);
    std::cout << "MemPool\n";
    if (!order_example(scan_pool)) {
        return 1;
    }
    std::cout << "UnionMemPool\n";
    if (!order_example(union_pool) || !union_lifetime_check() || !union_shutdown_check()) {
        std::cerr << "union pool verification failed\n";
        return 1;
    }
    util_hand::UnionMemPoolByHand<Order> hand_pool(2);
    std::cout << "UnionMemPoolByHand\n";
    return order_example(hand_pool) ? 0 : 1;
}
