#include "../single_book/v1/order_book.hpp"
#include "../single_book/v3/order_book.hpp"
#include "../market_books/v1/market_books.hpp"
#include <array>
#include <iostream>

using namespace itch;
template<template<class> class Q>
void verify(unsigned width) {
    std::pmr::unsynchronized_pool_resource pool;
    book::v3::OrderBook<Q> candidate(pool,width);
    book::v1::OrderBook ref;
    const auto check = [&] {
        if (ref.size() != candidate.size() || ref.best() != candidate.best())
            throw std::runtime_error("BBO or count");
        for (char s : {'B','S'}) {
            if (ref.levels(s) != candidate.levels(s)) throw std::runtime_error("levels");
            for (auto l : ref.levels(s)) {
                const auto queue = ref.orders_at(s,l.price);
                if (candidate.orders_at(s,l.price) != queue) throw std::runtime_error("FIFO");
                for (auto n : queue) if (candidate.find(n.id) != n) throw std::runtime_error("ID");
            }
        }
    };
    auto both = [&](auto operation) { operation(ref); operation(candidate); check(); };
    // 跨字边界、低价网格、离网格溢出、极端价格及大幅重定位。
    OrderId id = 1000;
    for (Price p : std::array<Price,10>{0,1,63,64,4095,9999,10000,10001,500000,UINT32_MAX})
        for (char s : {'B','S'}) {
            ++id; both([&](auto& b){ b.add(id,s,p,9); });
        }
    // 长单档中连续删除中部触发墓碑整理；保留两端并频繁复用节点和独立链接槽。
    for (unsigned i=1; i<=80; ++i) both([&](auto& b){ b.add(i,'B',25000,5); });
    // 替单先准备远处的新格子，会在摘旧单前移动整窗；余下 79 单的队列必须仍然有效。
    both([&](auto& b){ b.replace(80,801,1000000,5); });
    both([&](auto& b){ b.replace(801,80,25000,5); });
    for (unsigned i=2; i<=41; ++i) both([&](auto& b){ b.erase(i); });
    // 同价替换越过墓碑压紧阈值，新单应处在队尾且下次仍可直接摘除。
    both([&](auto& b){ b.replace(42,142,25000,5); });
    both([&](auto& b){ b.erase(142); });
    for (unsigned i=43; i<=65; ++i) both([&](auto& b){ b.erase(i); });
    for (unsigned i=66; i<=80; ++i) {
        both([&](auto& b){ b.replace(i,2000+i,25000,7); });
        both([&](auto& b){ b.reduce(2000+i,3); });
        both([&](auto& b){ b.replace(2000+i,3000+i,10001,4); });
        both([&](auto& b){ b.reduce(3000+i,4); });
    }
    both([&](auto& b){ b.erase(1); });
    for (OrderId i=1001; i<=id; ++i) both([&](auto& b){ b.erase(i); });
}
int main() {
    using namespace book::v3;
    for (auto w : {64,256,1024,4096}) {
        verify<Intrusive>(w); verify<SmallFour>(w);
        verify<Tombstones>(w); verify<SeparateLinks>(w);
    }
    market::v1::MarketBooks<OrderBook<>> market;
    market.apply(3, fast::Event{.kind='A', .side='B', .id=1, .price=100, .shares=5});
    market.apply(8, fast::Event{.kind='A', .side='S', .id=1, .price=101, .shares=8});
    market.apply(3, fast::Event{.kind='E', .id=1, .shares=5});
    if (market.book_count() != 2 || market.book(3)->size() || market.book(8)->size() != 1)
        throw std::runtime_error("market routing");
    // 超过一个节点块，在两只股票间复用回收槽；销毁一本簿不能使另一本的活单失效。
    OrderBook<>::NodeStorage shared(std::pmr::get_default_resource());
    OrderBook<> survivor(shared,64);
    {
        OrderBook<> temporary(shared,64);
        for (OrderId i=1; i<=1100; ++i) temporary.add(i,'B',100,1);
        for (OrderId i=1; i<=500; ++i) temporary.erase(i);
        for (OrderId i=1; i<=500; ++i) survivor.add(i,'S',200,2);
    }
    if (survivor.quantity('S',200) != 1000 || survivor.orders_at('S',200).size() != 500)
        throw std::runtime_error("shared node storage");
    std::cout << "PASS four widths and four FIFO policies against v1\n";
}
