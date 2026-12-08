#include "util/seq_lock.hpp"
#include "util/spmc_broadcast_queue.hpp"

#include <array>
#include <barrier>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <thread>

namespace {

struct Quote {
    std::uint64_t bid;
    std::uint64_t ask;
    bool operator==(const Quote&) const = default;
};

// 三版快照里只读最后一版。买卖价之间的关系也用于下面的并发校验。
bool snapshot_example() {
    util::SeqLock<Quote> snapshot({100, 102});
    if (snapshot.try_read() != Quote{100, 102}) return false;
    snapshot.publish({101, 103});
    snapshot.publish({102, 104});
    const auto q = snapshot.try_read();
    if (q != Quote{102, 104}) return false;
    std::cout << "snapshot: bid=" << q->bid << " ask=" << q->ask << '\n';
    return true;
}

// 第二条 9 字节记录从 8 字节边界后一个字节处开始，覆盖未对齐输入和末尾短块。
bool unaligned_snapshot() {
    using Record = std::array<std::uint8_t, 9>;
    alignas(std::uint64_t) const Record records[] = {{}, {1, 2, 3, 4, 5, 6, 7, 8, 9}};
    util::SeqLock<Record> snapshot(records[0]);
    snapshot.publish(records[1]);
    return snapshot.try_read() == records[1];
}

// 快读者每条都取；慢读者落后超过两格，先得到缺口，再从仍保留的最老一条继续。
bool broadcast_example() {
    using Queue = util::SpmcBroadcastQueue<Quote, 2>;
    Queue queue;
    auto fast = queue.subscribe();
    auto slow = queue.subscribe();
    Quote q{};
    for (std::uint64_t bid = 101; bid <= 104; ++bid) {
        queue.publish({bid, bid + 2});
        if (fast.try_read(q).status != Queue::Status::message || q.bid != bid) return false;
    }
    auto late = queue.subscribe();
    if (late.try_read(q).status != Queue::Status::empty) return false;
    q = {};
    const auto gap = slow.try_read(q);
    if (gap.status != Queue::Status::overrun || gap.missed != 2 || q != Quote{}) return false;
    std::cout << "slow reader: missed " << gap.missed << ", retained bids";
    for (std::uint64_t bid = 103; bid <= 104; ++bid) {
        if (slow.try_read(q).status != Queue::Status::message || q != Quote{bid, bid + 2}) return false;
        std::cout << ' ' << q.bid;
    }
    std::cout << '\n';
    if (slow.try_read(q).status != Queue::Status::empty) return false;
    queue.publish({105, 107});
    return late.try_read(q).status == Queue::Status::message && q == Quote{105, 107};
}

// 多轮覆盖同一格。每个读者独立核算「读到的 + 漏掉的」，并检查两个字段来自同一版。
template <std::size_t Capacity>
bool concurrent_check() {
    using Queue = util::SpmcBroadcastQueue<Quote, Capacity>;
    constexpr std::uint64_t count = 40'000;
    Queue queue;
    util::SeqLock<Quote> snapshot({0, 2});
    std::barrier start(3);
    auto consume = [&](bool& passed) {
        auto reader = queue.subscribe();
        start.arrive_and_wait();
        std::uint64_t next = 1;
        while (next <= count) {
            if (const auto quote = snapshot.try_read(); quote && quote->ask != quote->bid + 2) return;
            Quote q{};
            const auto result = reader.try_read(q);
            if (result.status == Queue::Status::message) {
                if (q != Quote{next, next + 2} || result.missed != 0) return;
                ++next;
            } else if (result.status == Queue::Status::overrun) {
                if (q != Quote{} || result.missed == 0 || result.missed > count - next) return;
                next += result.missed;
            } else {
                if (q != Quote{} || result.missed != 0) return;
                std::this_thread::yield();
            }
        }
        passed = true;
    };
    bool first_ok = false, second_ok = false;
    std::jthread first([&] { consume(first_ok); });
    std::jthread second([&] { consume(second_ok); });
    start.arrive_and_wait();
    for (std::uint64_t i = 1; i <= count; ++i) {
        snapshot.publish({i, i + 2});
        queue.publish({i, i + 2});
    }
    first.join();
    second.join();
    return first_ok && second_ok && snapshot.try_read() == Quote{count, count + 2};
}

}  // namespace

int main() {
    if (!snapshot_example() || !unaligned_snapshot() || !broadcast_example() ||
        !concurrent_check<1>() || !concurrent_check<7>()) {
        std::cerr << "market data verification failed\n";
        return 1;
    }
}
