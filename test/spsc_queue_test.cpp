#include "util/spsc_queue.hpp"

#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>

namespace {

bool boundary_check() {
    // 容量 2 都可用。满时应保留传入的所有权，归还一格后应能绕回复用。
    util::SpscQueue<std::unique_ptr<int>, 2> queue;
    if (queue.try_pop() || !queue.try_emplace(std::make_unique<int>(1))
        || !queue.try_emplace(std::make_unique<int>(2))) {
        return false;
    }
    auto third = std::make_unique<int>(3);
    if (queue.try_emplace(std::move(third)) || !third) {
        return false;
    }
    auto first = queue.try_pop();
    if (!first || **first != 1 || !queue.try_emplace(std::move(third)) || third) {
        return false;
    }
    auto second = queue.try_pop();
    auto last = queue.try_pop();
    return second && **second == 2 && last && **last == 3 && !queue.try_pop();
}

struct Positive {
    explicit Positive(int n) : value(n) {
        if (n < 0) {
            throw std::invalid_argument("negative value");
        }
    }

    int value;
};

bool construction_check() {
    // 构造没完成时，消费者看不到这个槽，生产者可以再次使用它。
    util::SpscQueue<Positive, 1> queue;
    try {
        (void)queue.try_emplace(-1);
        return false;
    } catch (const std::invalid_argument&) {
        if (queue.try_pop() || !queue.try_emplace(42)) {
            return false;
        }
    }
    const auto value = queue.try_pop();
    return value && value->value == 42;
}

bool callback_check() {
    util::SpscQueue<Positive, 1> queue;
    int reads = 0;
    auto read = [&](const Positive& p) { reads += p.value; };
    if (queue.try_read_with(read)) return false;
    try {
        (void)queue.try_write_with([](Positive&) { throw std::runtime_error("cancel"); }, 1);
        return false;
    } catch (const std::runtime_error&) {}
    if (queue.try_read() || !queue.try_write_with([](Positive& p) { ++p.value; }, 41)) return false;
    int writes = 0;
    if (queue.try_write_with([&](Positive&) { ++writes; }, 2) || writes != 0) return false;
    if (!queue.try_read_with(read) || reads != 42) return false;
    if (!queue.try_write(Positive{7})) return false;
    const auto last = queue.try_read();
    return last && last->value == 7 && !queue.try_read_with(read) && reads == 42;
}

bool concurrent_check() {
    // 开两个执行流，跨多轮绕回校验没有乱序、重复或丢失。
    util::SpscQueue<int, 7> queue;
    constexpr int count = 100'000;
    std::thread producer([&] {
        for (int i = 0; i < count; ++i) {
            while (!queue.try_emplace(i)) {
                std::this_thread::yield();
            }
        }
    });
    bool in_order = true;
    for (int expected = 0; expected < count; ++expected) {
        auto value = queue.try_pop();
        while (!value) {
            std::this_thread::yield();
            value = queue.try_pop();
        }
        in_order = in_order && *value == expected;
    }
    producer.join();
    return in_order && !queue.try_pop();
}

}  // namespace

int main() {
    if (!boundary_check() || !construction_check() || !callback_check() || !concurrent_check()) {
        std::cerr << "SPSC verification failed\n";
        return 1;
    }
    std::cout << "SPSC verified: capacity, ownership, construction failure and 100000 FIFO records\n";
}
