// 从 WSL 直接编译：g++-14 -std=c++20 -O2 reference_book.cpp -o /tmp/itch-reference
#include "../../itch/itch_input.hpp"
#include "../../itch/mapped_file.hpp"
#include "reference_book.hpp"

#include <charconv>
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
std::uint64_t number(std::string_view bytes, std::size_t pos, std::size_t width) {
    const auto field = bytes.substr(pos, width);
    if (field.size() != width) throw std::runtime_error("short ITCH field");
    std::uint64_t value = 0;
    for (unsigned char byte : field) value = (value << 8) | byte;
    return value;
}

void apply_message(itch::ReferenceBook& book, std::string_view m) {
    const auto id = number(m, 11, 8);
    switch (m[0]) {
    case 'A': case 'F':
        book.add(id, m.at(19), number(m, 32, 4), number(m, 20, 4));
        break;
    case 'E': case 'C': case 'X':
        // C 的成交价可与挂单价不同。扣的是这个 ID 的余量，原挂单仍在原价位。
        book.reduce(id, number(m, 19, 4));
        break;
    case 'D':
        book.erase(id);
        break;
    case 'U':
        book.replace(id, number(m, 19, 8), number(m, 31, 4), number(m, 27, 4));
        break;
    }
}

void print_state(const itch::ReferenceBook& book, const Query& query) {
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

void replay(itch::fast::Bytes input, std::string_view symbol, const Query& query) {
    std::optional<unsigned> locate;
    itch::ReferenceBook book;
    itch::fast::FrameCursor cursor(input);
    std::size_t frames = 0, updates = 0;
    for (auto body = cursor.next(); !body.empty(); body = cursor.next()) {
        // 游标跳过两字节长度前缀；参考解码器直接查看原缓冲区中的消息体。
        const std::string_view frame{reinterpret_cast<const char*>(body.data()), body.size()};
        ++frames;
        const auto stock = number(frame, 1, 2);
        if (frame[0] == 'R') {
            auto name = frame.substr(11, 8);
            while (name.ends_with(' ')) name.remove_suffix(1);
            if (name == symbol) locate = stock;
        } else if (stock == locate && std::string_view("AFECXDU").find(frame[0]) != std::string_view::npos) {
            apply_message(book, frame);
            ++updates;
            if (query.trace) {
                std::cout << "update=" << updates << " frame=" << frames << " type=" << frame[0]
                          << " id=" << number(frame, 11, 8);
                if (frame[0] == 'U') std::cout << " new_id=" << number(frame, 19, 8);
                std::cout << ' ';
                print_state(book, query);
            }
        }
        if (locate && query.at == updates) break;
    }
    if (!locate) throw std::runtime_error("stock directory entry missing");
    if (query.at && updates < *query.at) throw std::runtime_error("requested update is past end of input");
    std::cout << symbol << " frames=" << frames << " book_updates=" << updates << '\n';
    print_state(book, query);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "usage: reference_book FILE.itch SYMBOL [--trace] [--at N] [--order ID] [--level B|S PRICE]\n";
        return 1;
    }
    try {
        const auto query = parse_query(argc, argv);
        const itch::fast::MappedFile mapping(argv[1]);
        replay(mapping.bytes(), argv[2], query);
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
