// 手动查单工具保留独立的逐帧读法；性能与全市场验证使用 mmap 入口。
#ifdef QUERY_BOOK_V2
#include "../single_book/v2/order_book.hpp"
using QueryBook = itch::book::v2::OrderBook;
#else
#include "../single_book/v1/order_book.hpp"
using QueryBook = itch::book::v1::OrderBook;
#endif

#include <array>
#include <charconv>
#include <fstream>
#include <iostream>
#include <limits>
#include <string_view>

namespace {

struct Query {
    bool trace = false;
    std::optional<std::uint64_t> at;  // 第 N 条修改簿的事件之后，0 代表空簿。
    std::optional<itch::OrderId> order;
    struct PriceQuery { char side; itch::Price price; };
    std::optional<PriceQuery> level;
};

std::uint64_t parse_unsigned(std::string_view text) {
    std::uint64_t result{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), result);
    if (error != std::errc{} || end != text.data() + text.size())
        throw std::runtime_error("expected an unsigned decimal integer");
    return result;
}

Query parse_query(int argc, char** argv) {
    Query q;
    for (int i = 3; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--trace") q.trace = true;
        else if (arg == "--at" && i + 1 < argc) q.at = parse_unsigned(argv[++i]);
        else if (arg == "--order" && i + 1 < argc) q.order = parse_unsigned(argv[++i]);
        else if (arg == "--level" && i + 2 < argc) {
            const std::string_view side = argv[++i];
            const auto price = parse_unsigned(argv[++i]);
            if ((side != "B" && side != "S") || price > std::numeric_limits<itch::Price>::max())
                throw std::runtime_error("--level expects B/S and an integer ITCH price");
            q.level = Query::PriceQuery{side.front(), static_cast<itch::Price>(price)};
        } else throw std::runtime_error("unknown option or missing option argument");
    }
    return q;
}

// 消息体是大端序。按字节取值，不依赖主机的对齐和字节序。
template<class UInt>
UInt number(std::string_view bytes, std::size_t pos) {
    const auto field = bytes.substr(pos, sizeof(UInt));
    if (field.size() != sizeof(UInt)) throw std::runtime_error("short ITCH field");
    UInt value = 0;
    for (unsigned char byte : field) value = static_cast<UInt>((value << 8) | byte);
    return value;
}

void apply_message(QueryBook& book, std::string_view m) {
    const auto id = number<itch::OrderId>(m, 11);
    switch (m[0]) {
    case 'A': case 'F':
        book.add(id, m.at(19), number<itch::Price>(m, 32), number<std::uint32_t>(m, 20));
        break;
    case 'E': case 'C': case 'X':
        // C 的成交价可与挂单价不同。扣的是这个 ID 的余量，原挂单仍在原价位。
        book.reduce(id, number<std::uint32_t>(m, 19));
        break;
    case 'D':
        book.erase(id);
        break;
    case 'U':
        book.replace(id, number<itch::OrderId>(m, 19), number<itch::Price>(m, 31), number<std::uint32_t>(m, 27));
        break;
    }
}

void print_state(const QueryBook& book, const Query& query) {
    const auto [bid, ask] = book.best();
    std::cout << "live_orders=" << book.size();
    if (bid) std::cout << " bid=" << bid->price << 'x' << bid->shares;
    if (ask) std::cout << " ask=" << ask->price << 'x' << ask->shares;
    if (query.order) {
        std::cout << " order[" << *query.order << "]=";
        if (const auto order = book.find(*query.order))
            std::cout << order->side << '@' << order->price << 'x' << order->shares;
        else std::cout << "absent";
    }
    if (query.level) {
        const auto [side, price] = *query.level;
        const auto orders = book.orders_at(side, price);
        std::cout << " level[" << side << '@' << price << "]=" << book.quantity(side, price) << " queue=";
        for (std::size_t i = 0; i < orders.size(); ++i) {
            if (i) std::cout << ',';
            std::cout << orders[i].id << 'x' << orders[i].shares;
        }
        if (orders.empty()) std::cout << '-';
    }
    std::cout << '\n';
}

void replay(std::istream& input, std::string_view symbol, const Query& query) {
    std::optional<std::uint16_t> locate;
#ifdef QUERY_BOOK_V2
    std::pmr::unsynchronized_pool_resource pool;
    QueryBook book(pool);
#else
    QueryBook book;
#endif
    std::size_t frames = 0, updates = 0;
    // 每帧有两字节大端长度。输入缓冲区大小固定，整场回放反复使用。
    std::array<char, 65535> buffer;
    char prefix[2];
    while (input.read(prefix, sizeof(prefix))) {
        const auto length = number<std::uint16_t>({prefix, sizeof(prefix)}, 0);
        if (length < 11 || !input.read(buffer.data(), length))
            throw std::runtime_error("invalid ITCH frame length");
        const std::string_view frame{buffer.data(), static_cast<std::size_t>(length)};
        ++frames;
        const auto stock = number<std::uint16_t>(frame, 1);
        if (frame[0] == 'R') {
            auto name = frame.substr(11, 8);
            while (name.ends_with(' ')) name.remove_suffix(1);
            if (name == symbol) locate = stock;
        } else if (stock == locate && std::string_view("AFECXDU").find(frame[0]) != std::string_view::npos) {
            apply_message(book, frame);
            ++updates;
            if (query.trace) {
                std::cout << "update=" << updates << " frame=" << frames << " type=" << frame[0]
                          << " id=" << number<itch::OrderId>(frame, 11);
                if (frame[0] == 'U') std::cout << " new_id=" << number<itch::OrderId>(frame, 19);
                std::cout << ' ';
                print_state(book, query);
            }
        }
        if (locate && query.at == updates) break;
    }
    if (!input && (!input.eof() || input.gcount() != 0)) throw std::runtime_error("short ITCH frame prefix");
    if (!locate) throw std::runtime_error("stock directory entry missing");
    if (query.at && updates < *query.at) throw std::runtime_error("requested update is past end of input");
    std::cout << symbol << " frames=" << frames << " book_updates=" << updates << '\n';
    print_state(book, query);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "usage: order_book_replay FILE.itch SYMBOL [--trace] [--at N] [--order ID] [--level B|S PRICE]\n";
        return 1;
    }
    try {
        const auto query = parse_query(argc, argv);
        std::ifstream input(argv[1], std::ios::binary);
        if (!input) throw std::runtime_error("cannot open ITCH file");
        replay(input, argv[2], query);
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
