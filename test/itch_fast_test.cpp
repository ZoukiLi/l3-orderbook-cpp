#include "../experiments/itch/book_feed.hpp"
#include "../experiments/itch/fast_book.hpp"
#include "../itch/mapped_file.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <iostream>
#include <map>
#include <numeric>
#include <random>
#include <set>
#include <span>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace itch;
using namespace itch::fast;
using Key = std::pair<char, Price>;

void require(bool condition, const char* error) {
    if (!condition) throw std::runtime_error(error);
}

Event event(char kind, OrderId id, char side = 0, Price price = 0,
            std::uint32_t shares = 0, OrderId replacement = 0) {
    Event e{};
    e.kind = kind; e.id = id; e.side = side;
    e.price = price; e.shares = shares; e.new_id = replacement;
    return e;
}

void apply_reference(ReferenceBook& book, const Event& e) {
    switch (e.kind) {
    case 'A': case 'F': book.add(e.id, e.side, e.price, e.shares); break;
    case 'E': case 'C': case 'X': book.reduce(e.id, e.shares); break;
    case 'D': book.erase(e.id); break;
    case 'U': book.replace(e.id, e.new_id, e.price, e.shares); break;
    default: throw std::runtime_error("unexpected reference update");
    }
}

// 下游只用事件中的标识、挂价、余量和价档总量，独立重建。读者不访问写者的簿。
class Differential {
    Book fast_;
    Publisher<2> output_;
    ReferenceBook reference_;
    std::map<Key, std::uint64_t> depth_;
    std::map<Key, std::vector<OrderId>> fifo_;
    struct Seen { Key level; std::uint32_t shares; };
    std::map<OrderId, Seen> downstream_;
    std::uint64_t updates_{};

public:
    Differential(std::size_t capacity, Price low, Price high, Price tick)
        : fast_(capacity, low, high, tick) {}

    template<class Submit>
    void step_with(const Event& e, Submit&& submit) {
        const auto old = reference_.find(e.id);
        apply_reference(reference_, e);
        const auto id = e.kind == 'U' ? e.new_id : e.id;
        const auto fresh = reference_.find(id);
        const auto& resting = fresh ? *fresh : old.value();
        const Key current{resting.side, resting.price};
        std::set<Key> touched{current};
        if (old) touched.emplace(old->side, old->price);
        ++updates_;

        require(submit(fast_, output_), "unexpected backpressure in differential test");
        require(output_.try_read([&](const PublishedEvent& p) {
            require(p.sequence == updates_ && p.update.kind == e.kind && p.update.id == e.id &&
                    p.update.new_id == e.new_id && p.update.side == e.side &&
                    p.update.shares == e.shares && p.update.price == e.price &&
                    p.update.match_id == e.match_id && p.update.printable == e.printable,
                    "altered L3 event");
            require(p.side == current.first && p.price == current.second &&
                    p.remaining == (fresh ? fresh->shares : 0), "wrong published resting order");
            require(p.level_count == touched.size(), "wrong number of affected L2 levels");
            std::set<Key> received;
            for (unsigned i = 0; i < p.level_count; ++i) {
                const auto& level = p.levels[i];
                const Key key{level.side, level.price};
                received.insert(key);
                if (level.shares) depth_[key] = level.shares;
                else depth_.erase(key);
            }
            require(received == touched, "wrong L2 levels on replace or reduce");

            const char kind = p.update.kind;
            if (kind == 'U' || p.remaining == 0) {
                const auto old_key = downstream_.at(p.update.id).level;
                require(std::erase(fifo_[old_key], p.update.id) == 1, "L3 deletion missed its FIFO node");
                downstream_.erase(p.update.id);
            }
            if (kind == 'U' || kind == 'A' || kind == 'F')
                fifo_[{p.side, p.price}].push_back(id);
            if (p.remaining) downstream_[id] = {{p.side,p.price}, p.remaining};
        }), "missing committed event");

        // 每一步都验证 L1、涉及的全部 L2 档、档内每个 L3 节点及其下游余量。
        const auto top = output_.latest();
        const auto [bid, ask] = reference_.best();
        const L1Snapshot expected{updates_, bid ? bid->shares : 0, ask ? ask->shares : 0,
                                  bid ? bid->price : 0, ask ? ask->price : 0};
        require(top && *top == expected, "L1 snapshot differs from reference");
        require(fast_.size() == reference_.size() && downstream_.size() == reference_.size(),
                "wrong L3 order count");
        for (auto [side, price] : touched) {
            const auto orders = reference_.orders_at(side, price);
            const auto& ids = fifo_[{side, price}];
            std::uint64_t sum{};
            std::size_t i{};
            require(ids.size() == orders.size(), "wrong downstream FIFO size");
            fast_.for_each_at(side, price, [&](const Order& order) {
                require(i < orders.size(), "excess FIFO node");
                const auto& want = orders[i];
                require(ids[i++] == want.id && order.id == want.id && order.side == want.side &&
                        order.price == want.price && order.shares == want.shares &&
                        order.arrival == want.arrival && downstream_.at(want.id).shares == want.shares,
                        "wrong L3 state or FIFO priority");
                const auto found = fast_.find(want.id);
                require(found && found->id == want.id && found->shares == want.shares,
                        "incorrect ID lookup after churn");
                sum += want.shares;
            });
            const auto level = depth_.find({side, price});
            require(i == orders.size() && fast_.quantity(side, price) == sum &&
                    reference_.quantity(side, price) == sum &&
                    (sum ? level != depth_.end() && level->second == sum : level == depth_.end()),
                    "incorrect level total or FIFO length");
        }
        if (!reference_.find(e.id)) require(!fast_.find(e.id), "deleted or replaced ID still present");
    }
    void step(const Event& e) {
        step_with(e, [&](auto& book, auto& out) { return out.try_apply(book, e); });
    }
    template<bool Simd = false, bool Hints = false>
    void step_frame(const Event& expected, Bytes body, std::uint16_t locate) {
        step_with(expected, [&](auto& book, auto& out) {
            return on_frame<Simd,Hints>(body, locate, book, out) == FeedResult::published;
        });
    }
    auto count() const { return updates_; }
    const ReferenceBook& oracle() const { return reference_; }
};

void directed() {
    Differential d(3, 0, 8192, 1);
    d.step(event('A', 90, 'B', 0, 200));    // 真正零元的档位与空侧分开表示。
    d.step(event('F', 20, 'B', 0, 37));
    d.step(event('A', 30, 'S', 8192, 50));
    d.step(event('U', 90, 0, 0, 150, 91));  // 满池、同价换号，挪到 FIFO 队尾。
    auto execution = event('C', 91, 0, 12, 17);
    execution.match_id = 424242; execution.printable = 'Y';
    d.step(execution);                      // 挂价 0，成交价 12，只有挂价的余量改变。
    d.step(event('U', 20, 0, 4096, 9, 3));
    d.step(event('E', 3, 0, 0, 9));
    d.step(event('X', 91, 0, 0, 133));
    d.step(event('D', 30));
}

// 手工按规范组帧，用独立的预期标量核对所有真实入口（含 SSSE3、分支提示）。
std::vector<std::byte> wire(const Event& e) {
    std::size_t size{};
    switch (e.kind) {
    case 'A': case 'C': size = 36; break;
    case 'F': size = 40; break;
    case 'E': size = 31; break;
    case 'X': size = 23; break;
    case 'D': size = 19; break;
    case 'U': size = 35; break;
    default: throw std::logic_error("bad fixture kind");
    }
    std::vector<std::byte> body(size);
    auto put = [&](std::size_t offset, std::size_t width, std::uint64_t field) {
        while (width) {
            body.at(offset + --width) = static_cast<std::byte>(field & 255);
            field >>= 8;
        }
    };
    put(0, 1, e.kind); put(1, 2, 314); put(11, 8, e.id);
    switch (e.kind) {
    case 'A': case 'F':
        put(19, 1, e.side); put(20, 4, e.shares); put(32, 4, e.price); break;
    case 'C':
        put(31, 1, e.printable); put(32, 4, e.price); [[fallthrough]];
    case 'E':
        put(23, 8, e.match_id); [[fallthrough]];
    case 'X':
        put(19, 4, e.shares); break;
    case 'U':
        put(19, 8, e.new_id); put(27, 4, e.shares); put(31, 4, e.price); break;
    }
    return body;
}

template<bool Simd, bool Hints>
void wire_events() {
    static constexpr OrderId id = 0x1234abcd89ef9876ULL;
    Differential d(4, 0, 300, 1);
    auto executed = event('E', id, 0, 0, 2);
    executed.match_id = 0x7890123456abcdefULL;
    auto priced = event('C', 77, 0, 301, 0xab);
    priced.match_id = executed.match_id + 1; priced.printable = 'N';
    for (const auto& e : {event('A',id,'B',300,0x02040305), event('F',77,'S',299,255),
                          executed, priced, event('X',id,0,0,9), event('U',77,0,200,14,id+2),
                          event('D',id+2), event('D',id)}) {
        auto body = wire(e);
        d.step_frame<Simd,Hints>(e, body, 314);
    }
    Book book(1, 1, 300, 1);
    Publisher<1> out;
    auto msg = wire(event('A',id,'B',299,17));
    require(on_frame<Simd,Hints>(msg, 315, book, out) == FeedResult::ignored,
            "wrong instrument changed state");
    // 不完整的 ADD 在解码阶段抛出，预留槽会回滚；之后合法帧仍然是序号 1。
    bool rejected{};
    try { (void)on_frame<Simd,Hints>(Bytes(msg).first(35),314,book,out); }
    catch (const std::exception&) { rejected = true; }
    require(rejected && !book.size() && out.latest()->sequence == 0, "partial effect on truncated input");
    require(on_frame<Simd,Hints>(msg,314,book,out) == FeedResult::published, "could not reuse rolled-back slot");
    require(on_frame<Simd,Hints>(wire(event('D',id)),314,book,out) == FeedResult::full &&
            book.size() == 1 && out.latest()->sequence == 1, "full input lost its retry boundary");
    // 接收者可立即覆盖输入缓冲区。消费者晚一些才读，订单和事件仍取自各自的持久存储。
    std::ranges::fill(msg, std::byte{0});
    require(out.try_read([&](const PublishedEvent& e) {
        require(e.update.id == id && e.update.price == 299 && e.remaining == 17,
                "published event borrowed mutable input");
    }) && book.find(id)->shares == 17, "book borrowed mutable input");
}

void price_index() {
    Book book(9, 1, 25001, 2);
    const std::array<Price,8> prices{1, 127, 129, 131, 8191, 8193, 24579, 25001};
    for (char side : {'B','S'}) {
        for (std::size_t i = 0; i < prices.size(); ++i) book.add(i,side,prices[i],7);
        auto expected = prices;
        if (side == 'B') std::ranges::reverse(expected);
        for (std::size_t depth = 0; depth <= expected.size(); ++depth) {
            std::size_t count{};
            book.for_each_level(side,depth,[&](const Level& level) {
                require(count < depth && expected[count++] == level.price && level.shares == 7,
                        "wrong bounded L2 ladder order");
            });
            require(count == depth, "short L2 ladder");
        }
        for (std::size_t i = 0; i < prices.size(); ++i) book.erase(i);
    }
    // 出界价格、不对齐价格和超容量均在修改以前报错。
    Book tight(1, 5, 11, 2);
    tight.add(0, 'B', 5, 1);
    for (auto invalid : {event('U',0,0,6,2,2), event('U',0,0,101,2,2), event('A',3,'S',7,1)}) {
        bool rejected{};
        try {
            if (invalid.kind == 'U') tight.replace(0,2,invalid.price,2);
            else tight.add(3,'S',7,1);
        } catch (const std::exception&) { rejected = true; }
        require(rejected && tight.size() == 1 && tight.find(0)->shares == 1, "invalid input changed book");
    }
}

void randomized() {
    Differential d(64, 0, 8192, 1);
    const std::array<Price, 10> prices{0, 1, 2, 63, 64, 65, 100, 4095, 4096, 8192};
    std::vector<OrderId> live;
    std::mt19937 rng(710381);
    OrderId serial = 1;
    for (int i = 0; i < 12000; ++i) {
        const auto choice = rng() % 100;
        const auto price = prices[rng() % prices.size()];
        const auto qty = 1 + rng() % 80;
        if (live.empty() || (live.size() < 64 && choice < 39)) {
            const auto id = (serial++ << 19) + 3;
            d.step(event(rng() % 2 ? 'A' : 'F', id, rng() % 2 ? 'B' : 'S', price, qty));
            live.push_back(id);
        } else {
            auto pos = rng() % live.size();
            const auto id = live[pos];
            if (choice < 66) {
                const auto replacement = (serial++ << 19) + 3;
                d.step(event('U', id, 0, price, qty, replacement));
                live[pos] = replacement;
            } else {
                auto before = d.oracle().find(id).value().shares;
                const char kinds[] = {'E', 'C', 'X', 'D'};
                const auto kind = kinds[rng() % 4];
                const auto part = rng() % 2 ? before : 1u;
                d.step(event(kind, id, 0, kind == 'C' ? price : 0, kind == 'D' ? 0 : part));
                if (kind == 'D' || before == part) {
                    live[pos] = live.back();
                    live.pop_back();
                }
            }
        }
    }
}

void backpressure() {
    Book book(2, 99, 101, 1);
    Publisher<1> out;
    auto add = event('A', 1, 'B', 100, 7);
    auto reduce = event('E', 1, 0, 0, 3);
    require(out.try_apply(book, add), "could not publish add");
    require(!out.try_apply_with(book, [&](Event&) { throw std::logic_error("decoded into a full ring"); }),
            "full ring accepted another update");
    require(out.latest()->sequence == 1 && book.find(1)->shares == 7, "partial effect on full queue");
    require(out.try_read([](const auto& p) { require(p.sequence == 1, "unexpected add sequence"); }), "missing add");
    const Event* slot{};
    require(out.try_apply_with(book, [&](Event& direct) { slot = &direct; direct = reduce; }), "retry failed");
    require(out.try_read([&](const auto& p) {
        require(slot == &p.update && p.sequence == 2 && p.remaining == 4, "copied event or doubled reduce");
    }), "missing retry");
    require(out.latest()->bid_shares == 4, "failed to publish latest BBO");
}

void concurrent_readers() {
    constexpr std::uint64_t pairs = 30000;
    Publisher<16> publisher;
    Book book(1, 100, 100, 1);
    std::atomic<bool> failed{}, done{};
    std::atomic<unsigned> ready{};
    std::jthread event_reader([&] {
        ready.fetch_add(1);
        for (std::uint64_t next = 1; next <= pairs * 2;) {
            if (!publisher.try_read([&](const auto& p) {
                if (p.sequence != next || p.update.id != (next + 1) / 2 ||
                    p.remaining != (next % 2 ? p.update.id : 0)) failed.store(true);
                ++next;
            })) std::this_thread::yield();
        }
    });
    std::jthread snapshot_reader([&] {
        ready.fetch_add(1);
        std::uint64_t last{};
        do {
            if (auto s = publisher.latest()) {
                auto size = s->sequence % 2 ? (s->sequence + 1) / 2 : 0;
                if (s->sequence < last || s->bid_shares != size || s->bid_price != (size ? 100 : 0) ||
                    s->ask_shares || s->ask_price) failed.store(true);
                last = s->sequence;
            }
        } while (!done.load());
    });
    while (ready.load() != 2) std::this_thread::yield();
    for (std::uint64_t id = 1; id <= pairs; ++id) {
        for (auto e : {event('A', id, 'B', 100, static_cast<std::uint32_t>(id)), event('D', id)})
            while (!publisher.try_apply(book, e)) std::this_thread::yield();
    }
    done.store(true);
    event_reader.join();
    snapshot_reader.join();
    require(!failed.load() && publisher.latest()->sequence == pairs * 2, "concurrent output mismatch");
}

// 可选的真实 BinaryFILE 回放。只依赖参数提供的数据；默认 CTest 离线可运行。
void file_check(const char* path, std::string_view symbol) {
    const MappedFile file(path);
    const auto data = file.bytes();
    const auto locate = find_locate(data, symbol).value();
    Price low = UINT32_MAX, high{}, tick{}, anchor{};
    std::size_t adds{};
    walk_frames(data, [&](Bytes frame) {
        decode(frame, locate, [&](const Event& e) {
            if (e.kind == 'A' || e.kind == 'F' || e.kind == 'U') {
                if (low == UINT32_MAX) anchor = e.price;
                tick = std::gcd(tick, std::max(anchor,e.price) - std::min(anchor,e.price));
                low = std::min(low, e.price); high = std::max(high, e.price);
                if (e.kind != 'U') ++adds;
            }
        });
    });
    require(adds > 0, "no events for selected symbol");
    Differential d(adds, low, high, tick ? tick : 1);
    walk_frames(data, [&](Bytes frame) {
        decode(frame, locate, [&](const Event& e) { d.step_frame(e, frame, locate); });
    });
    std::cout << symbol << " verified_updates=" << d.count() << " live=" << d.oracle().size() << '\n';
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc != 1 && argc != 3) throw std::runtime_error("usage: itch_fast_test [FILE.itch SYMBOL]");
        // 两条不同偏移的消息必须直接指向传入内存。数据来源可以是一段普通数组。
        std::array<std::byte, 26> input{};
        input[1] = input[14] = std::byte{11};
        FrameCursor cursor(input);
        require(cursor.next().data() == input.data()+2 && cursor.next().data() == input.data()+15 &&
                cursor.next().empty(), "framing copied or sliced the wrong memory");
        directed(); wire_events<false,false>(); wire_events<false,true>();
        if (has_simd()) { wire_events<true,false>(); wire_events<true,true>(); }
        price_index(); randomized(); backpressure(); concurrent_readers();
        if (argc == 3) file_check(argv[1], argv[2]);
        std::cout << "passed: L1/L2/L3 differential, FIFO, full-ring retry and concurrent output\n";
    } catch (const std::exception& ex) {
        std::cerr << ex.what() << '\n';
        return 1;
    }
}
