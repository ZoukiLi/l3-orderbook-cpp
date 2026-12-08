#pragma once
#include "single_book/v3/order_book.hpp"
#include "../itch/book_frames.hpp"
#ifdef BENCH_LATENCY
#include "../bench/latency.hpp"
#endif

namespace itch::native {
using Book = book::v3::OrderBook<>;
class Market {
    Book::NodeStorage nodes_;
    std::vector<std::unique_ptr<Book>> books_{65536};
    std::uint64_t updates_{};
public:
    explicit Market(std::size_t capacity) : nodes_(capacity) {}
    const Book* book(std::uint16_t loc) const {return books_[loc].get();}
    std::uint64_t updates() const {return updates_;}
    void prefetch(const std::byte* p) const {
        using fast::input_detail::be;
        if (auto* b=book(be<std::uint16_t>(p+1))) b->prefetch(be<std::uint64_t>(p+11));
    }
    // visit_order_frames checked the exact wire length before this pointer was published.
    void apply(const std::byte* p) {
#ifdef BENCH_LATENCY
        auto* sample=latency::sample(p);
        if (sample) {sample->type=static_cast<char>(*p); sample->begin=latency::now();}
#endif
        using fast::input_detail::be;
        const auto loc=be<std::uint16_t>(p+1);
        auto& book=books_[loc];
        if (!book) [[unlikely]] book=std::make_unique<Book>(nodes_);
        const auto id=be<std::uint64_t>(p+11);
        switch (static_cast<char>(*p)) {
        case 'A': case 'F':
            book->add(id,static_cast<char>(p[19]),be<std::uint32_t>(p+32),be<std::uint32_t>(p+20));
            break;
        case 'X': case 'C': case 'E':
            book->reduce(id,be<std::uint32_t>(p+19));
            break;
        case 'D': book->erase(id); break;
        case 'U':
            book->replace(id,be<std::uint64_t>(p+19),be<std::uint32_t>(p+31),be<std::uint32_t>(p+27));
            break;
        default: throw std::logic_error("expected an order update");
        }
        ++updates_;
#ifdef BENCH_LATENCY
        if (sample) sample->end=latency::now();
#endif
    }
};
}
