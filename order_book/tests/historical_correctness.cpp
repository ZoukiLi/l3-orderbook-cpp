// 同一个解码事件依次应用到两本簿。校验不在 benchmark 计时内。
#include "../market_books/v1/market_books.hpp"
#include "../single_book/v1/order_book.hpp"
#include "../single_book/v2/order_book.hpp"
#include "../../itch/mapped_file.hpp"
#include <iostream>
#include <sstream>

namespace {
using V1 = itch::book::v1::OrderBook;
using V2 = itch::book::v2::OrderBook;
using itch::fast::Bytes;
using itch::fast::Event;
template<class Book> using Market = itch::market::v1::MarketBooks<Book>;

std::string show(const std::optional<itch::Order>& order) {
    if (!order) return "absent";
    std::ostringstream out;
    out << order->id << '/' << order->side << '@' << order->price
        << 'x' << order->shares << '#' << order->arrival;
    return out.str();
}
std::string show(const std::optional<itch::Level>& level) {
    return level ? std::to_string(level->price) + "x" + std::to_string(level->shares) : "empty";
}
void compare(std::string_view field, std::uint64_t a, std::uint64_t b) {
    if (a != b) throw std::runtime_error(std::string(field) + " v1=" + std::to_string(a) + " v2=" + std::to_string(b));
}
template<class T>
void compare(std::string_view field, const std::optional<T>& a, const std::optional<T>& b) {
    if (a != b) throw std::runtime_error(std::string(field) + " v1=" + show(a) + " v2=" + show(b));
}

// 价档、FIFO 内的每笔订单和 ID 索引都应一致，包括两侧为空的簿。
void full_diff(const Market<V1>& left, const Market<V2>& right) {
    compare("book count", left.book_count(), right.book_count());
    for (unsigned loc = 0; loc <= UINT16_MAX; ++loc) {
        const auto* a = left.book(loc);
        const auto* b = right.book(loc);
        if (!a && !b) continue;
        try {
            compare("book present", a != nullptr, b != nullptr);
            compare("open orders", a->size(), b->size());
            std::size_t seen = 0;
            for (char side : {'B', 'S'}) {
                const auto prices = a->levels(side);
                const auto actual = b->levels(side);
                compare("level count", prices.size(), actual.size());
                for (std::size_t i = 0; i < prices.size(); ++i) {
                    compare("level", std::optional(prices[i]), std::optional(actual[i]));
                    const auto queue = a->orders_at(side, prices[i].price);
                    const auto other = b->orders_at(side, prices[i].price);
                    compare("FIFO length", queue.size(), other.size());
                    seen += queue.size();
                    std::uint64_t total = 0;
                    for (std::size_t j = 0; j < queue.size(); ++j) {
                        compare("FIFO order", std::optional(queue[j]), std::optional(other[j]));
                        compare("ID index", std::optional(queue[j]), b->find(queue[j].id));
                        total += queue[j].shares;
                    }
                    compare("level shares vs FIFO sum", prices[i].shares, total);
                }
            }
            compare("indexed vs queued orders", a->size(), seen);
        } catch (const std::exception& error) {
            throw std::runtime_error("checkpoint locate=" + std::to_string(loc) + " " + error.what());
        }
    }
}

void historical(Bytes file, const std::vector<std::string>& symbols) {
    Market<V1> left(symbols);
    Market<V2> right(symbols);
    std::size_t frames = 0, updates = 0;
    unsigned quarter = 1;
    itch::fast::walk_frames(file, [&](Bytes frame) {
        ++frames;
        const auto loc = itch::fast::stock_locate(frame);
        Event e;
        try {
            const auto selected = left.select(frame);
            if (right.select(frame) != selected) throw std::runtime_error("subscription mismatch");
            if (selected) {
                itch::fast::decode_into(frame, e);
                const auto* prior_book = left.book(loc);
                const auto old = prior_book ? prior_book->find(e.id) : std::nullopt;
                const auto& a = left.apply(loc, e);
                const auto& b = right.apply(loc, e);
                ++updates;
                const auto expected = a.best(), actual = b.best();
                compare("bid", expected.bid, actual.bid);
                compare("ask", expected.ask, actual.ask);
                compare("order count", a.size(), b.size());
                compare("order", a.find(e.id), b.find(e.id));
                if (e.kind == 'U') compare("replacement", a.find(e.new_id), b.find(e.new_id));
                if (old) compare("old level", a.quantity(old->side, old->price), b.quantity(old->side, old->price));
                if (!old || e.kind == 'U') {
                    const auto side = old ? old->side : e.side;
                    compare("new level", a.quantity(side, e.price), b.quantity(side, e.price));
                }
            }
            // 按文件字节进度停在第一条完整帧之后；收盘清空前也能验证深度。
            const auto end = static_cast<std::size_t>(frame.data() + frame.size() - file.data());
            if (quarter < 4 && end >= file.size() / 4 * quarter) {
                full_diff(left, right);
                ++quarter;
            }
        } catch (const std::exception& error) {
            std::ostringstream msg;
            msg << "frame=" << frames << " locate=" << loc << " kind=" << itch::fast::message_type(frame)
                << " id=" << e.id << " new_id=" << e.new_id << ' ' << error.what();
            throw std::runtime_error(msg.str());
        }
    });
    left.check_subscription();
    right.check_subscription();
    full_diff(left, right);
    std::cout << "PASS frames=" << frames << " updates=" << updates
              << " books=" << left.book_count() << " full_checks=" << quarter << '\n';
}

// 独立断言验证股票间的隔离，特意用相同 ID 检验路由。
template<class Book>
void lifecycle() {
    Market<Book> market;
    market.apply(1, Event{.kind='A', .side='B', .id=90, .price=100, .shares=5});
    market.apply(2, Event{.kind='F', .side='S', .id=90, .price=101, .shares=3});
    auto& book = market.apply(1, Event{.kind='A', .side='B', .id=20, .price=100, .shares=7});
    book.replace(90, 4, 100, 6);
    const auto queue = book.orders_at('B', 100);
    if (queue.size() != 2 || queue[0].id != 20 || queue[1].id != 4 || book.find(90))
        throw std::runtime_error("same-price replacement lost FIFO");
    market.apply(1, Event{.kind='C', .id=4, .price=99, .shares=2});
    const auto other_order = market.book(2)->find(90);
    if (book.quantity('B', 100) != 11 || !other_order || other_order->shares != 3)
        throw std::runtime_error("wrong level or cross-symbol update");
    book.erase(20);
    book.replace(4, 5, 98, 3);
    if (book.quantity('B', 100) || book.reduce(5, 3).remaining || book.best().bid)
        throw std::runtime_error("empty level survived removal");
}
} // namespace

int main(int argc, char** argv) try {
    if (argc == 2 && std::string_view(argv[1]) == "--self-test") {
        lifecycle<V1>();
        lifecycle<V2>();
        std::cout << "PASS two-symbol lifecycle\n";
        return 0;
    }
    if (argc < 2) throw std::invalid_argument("usage: historical_correctness FILE [SYMBOL ...]");
    const itch::fast::MappedFile file(argv[1]);
    const std::vector<std::string> symbols(argv + 2, argv + argc);
    historical(file.bytes(), symbols);
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
