#include "../v1/matching_engine.hpp"
#include "engine.hpp"

#include <cstdlib>
#include <iostream>
#include <random>

using namespace matcher;

int main() {
    MatchingEngine reference;
    // 故意只留一个池槽：覆盖堆回退、销毁时仍有挂单、部分成交后挂回余量。
    v2::Engine<> candidate(1);
    MatchResult out;
    unsigned step = 0;
    auto check = [&](const MatchResult& expected) {
        if (expected.reports != out.reports || expected.updates != out.updates) {
            std::cerr << "Differential failure at request " << step << '\n';
            std::exit(1);
        }
        ++step;
    };
    auto submit = [&](LimitOrder order) {
        candidate.submit(order, out);
        check(reference.submit(order));
    };
    auto cancel = [&](std::uint32_t client, OrderId id) {
        candidate.cancel(client, id, out);
        check(reference.cancel(client, id));
    };
    submit({1, 1, Side::buy, 99, 3});
    submit({1, 2, Side::sell, 101, 3});
    submit({2, 1, Side::buy, 102, 5});
    cancel(1, 1);
    submit({1, 1, Side::buy, 102, 1});

    // 双边交错、多个客户复用单号、无效委托和重复撤单。最后逐张撤单核对残簿。
    std::mt19937 rng(8128);
    for (unsigned i = 0; i < 50000; ++i) {
        const auto client = static_cast<std::uint32_t>(rng() % 4);
        const OrderId id = rng() % 64;
        if (rng() % 4 == 0) cancel(client, id);
        else {
            const Side side = rng() % 2 ? Side::buy : Side::sell;
            const Price price = 96 + rng() % 9;
            submit({client, id, side, price, static_cast<Qty>(rng() % 13)});
        }
    }
    for (unsigned client = 0; client < 4; ++client)
        for (OrderId id = 0; id < 64; ++id) cancel(client, id);
    // 同时留下池内与堆上的活跃节点，使内存检查器也覆盖非空簿关闭。
    submit({1, 1, Side::sell, 101, 1});
    submit({1, 2, Side::sell, 101, 1});
}
