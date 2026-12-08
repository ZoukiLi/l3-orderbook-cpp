// 两个目标编译同一驱动，以免上游 itch::Order 与本地同名类型冲突。
#include <itch/parser.hpp>
#include "../../itch/mapped_file.hpp"
#include "../../itch/itch_input.hpp"
#ifdef COMPARE_UPSTREAM
#include <itch/order_book.hpp>
#else
#include "../market_books/book_resources.hpp"
#include "../single_book/v1/order_book.hpp"
#include "../single_book/v2/order_book.hpp"
#include "../single_book/v3/order_book.hpp"
#endif
#include <algorithm>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <memory>
#include <string>
#include <sys/resource.h>

namespace {
using Clock = std::chrono::steady_clock;
using itch::fast::Event;
using Bytes = std::span<const std::byte>;
enum class Mode { parse, apply, bbo, latency, verify };

void mix(std::uint64_t& h, std::uint64_t x) { h = (h ^ x) * UINT64_C(1099511628211); }
struct Quote { unsigned bid{}, ask{}; std::uint64_t bid_qty{}, ask_qty{}; };

#ifdef COMPARE_UPSTREAM
using Pool = itch::OrderPool;
struct Original : itch::OrderBook {
    Original(Pool& pool, unsigned width) : itch::OrderBook(pool, width) {}
    void apply(const Event& e) {
        itch::Status status;
        switch (e.kind) {
        case 'A': case 'F': status = add(e.id, static_cast<itch::Side>(e.side), e.shares, e.price); break;
        case 'D': status = remove(e.id); break;
        case 'U': status = replace(e.id, e.new_id, e.shares, e.price); break;
        case 'X': status = cancel(e.id, e.shares); break;
        default: status = execute(e.id, e.shares);
        }
        if (status != itch::Status::ok) throw std::runtime_error("upstream rejected order event");
    }
    Quote quote() const {
        const auto b = best_bid(), a = best_ask();
        return {b.price, a.price, b.shares, a.shares};
    }
    std::size_t size() const { return order_count(); }
    void visit(char s, auto level, auto order) const {
        auto levels = depth(static_cast<itch::Side>(s));
        if (s == 'B') std::reverse(levels.begin(), levels.end()); // 两侧统一按升价做验证
        for (const auto& l : levels) {
            level(l.price, l.level->shares);
            for (auto* n = l.level->head; n; n = n->next) {
                if (find(n->reference) != n) throw std::runtime_error("bad ID index");
                order(n->reference, n->shares);
            }
        }
    }
    unsigned remaining(std::uint64_t id) const {
        auto* n = find(id);
        return n ? n->shares : 0;
    }
    std::size_t moves() const { return stats(itch::Side::bid).recenters + stats(itch::Side::ask).recenters; }
};
#else
template<class Book>
struct Local : Book {
    template<class Pool>
    Local(Pool& r, unsigned w) requires std::constructible_from<Book, Pool&, unsigned> : Book(r,w) {}
    template<class Pool>
    Local(Pool& r, unsigned) requires (!std::constructible_from<Book, Pool&, unsigned> &&
                                        std::constructible_from<Book, Pool&>) : Book(r) {}
    template<class Pool> Local(Pool&, unsigned) requires std::default_initializable<Book> : Book() {}
    void apply(const Event& e) {
        switch (e.kind) {
        case 'A': case 'F': this->add(e.id, e.side, e.price, e.shares); break;
        case 'D': this->erase(e.id); break;
        case 'U': this->replace(e.id, e.new_id, e.price, e.shares); break;
        default: this->reduce(e.id, e.shares);
        }
    }
    Quote quote() const {
        auto [b,a] = this->best();
        return {b ? b->price : 0, a ? a->price : 0, b ? b->shares : 0, a ? a->shares : 0};
    }
    void visit(char s, auto level, auto order) const {
        for (auto l : this->levels(s)) {
            level(l.price, l.shares);
            for (auto n : this->orders_at(s, l.price)) {
                if (this->find(n.id) != n || n.price != l.price || n.side != s)
                    throw std::runtime_error("bad ID index");
                order(n.id,n.shares);
            }
        }
    }
    unsigned remaining(std::uint64_t id) const {
        auto n = this->find(id);
        return n ? n->shares : 0;
    }
    std::size_t moves() const {
        if constexpr (requires { this->recenters(); }) return this->recenters();
        else return 0;
    }
};
#endif

// 解码仅取改簿所需字段；C 的成交价不会替代原挂价。
template<class M> Event decode(const M& m) {
    Event e{};
    e.kind = m.header.type;
    if constexpr (std::is_same_v<M, itch::ReplaceOrder>) {
        e.id = m.original_order_reference();
        e.new_id = m.replacement_order_reference();
    } else e.id = m.order_reference();
    if constexpr (requires { m.share_count(); }) e.shares = m.share_count();
    if constexpr (std::is_same_v<M, itch::AddOrder> || std::is_same_v<M, itch::ReplaceOrder>)
        e.price = m.price_ticks();
    if constexpr (std::is_same_v<M, itch::AddOrder>) e.side = m.side;
    return e;
}
struct FieldHash {
    std::uint64_t hash{};
    void feed(unsigned loc, const Event& e) {
        mix(hash,loc); mix(hash,e.kind); mix(hash,e.id); mix(hash,e.new_id);
        mix(hash,e.side); mix(hash,e.shares);
        mix(hash,e.kind == 'C' ? 0 : e.price);
    }
};

// 只解析的本地对照：折入和上游 visitor 相同的业务字段。
void local_parse(Bytes bytes, std::optional<unsigned> selected) {
    FieldHash fields;
    std::size_t frames{}, updates{};
    const auto start = Clock::now();
    itch::fast::walk_frames(bytes, [&](Bytes frame) {
        ++frames;
        const auto loc = itch::fast::stock_locate(frame);
        if (selected && loc != *selected) return;
        if (!itch::fast::is_book_type(itch::fast::message_type(frame))) return;
        Event e{};
        itch::fast::decode_into(frame,e);
        fields.feed(loc,e);
        ++updates;
    });
    const double seconds = std::chrono::duration<double>(Clock::now()-start).count();
    std::cout << std::fixed << std::setprecision(6) << seconds << ',' << frames << ',' << updates
              << ",0,0," << fields.hash << ",0,0,0,0,0,0,0\n";
}

template<class Book, Mode mode>
struct Run {
#ifdef COMPARE_UPSTREAM
    Pool pool;
#else
    itch::market::BookResources<Book> resources;
    decltype(resources.get()) pool = resources.get();
#endif
    std::vector<std::unique_ptr<Book>> books{65536};
    unsigned width;
    std::optional<unsigned> selected;
    std::uint64_t updates{}, count{}, hash{}, snapshot_hash{}, checkpoints{};
    FieldHash fields;
    std::vector<std::int64_t> samples;
    Run(unsigned w, std::optional<unsigned> s) : width(w), selected(s) {}

    // 在校验专场按 locate、方向、价、FIFO 顺序及余量散列，并校验档总量与索引。
    void checkpoint() {
        ++checkpoints;
        mix(snapshot_hash,updates);
        for (unsigned loc=0; loc < books.size(); ++loc) {
            if (!books[loc]) continue;
            const auto& b = *books[loc];
            mix(snapshot_hash,loc); mix(snapshot_hash,b.size());
            std::size_t seen = 0;
            for (char side : {'B','S'}) {
                mix(snapshot_hash,side);
                std::uint64_t total = 0, expected = 0;
                b.visit(side, [&](unsigned price, std::uint64_t qty) {
                    if (total != expected) throw std::runtime_error("level quantity mismatch");
                    expected = qty; total = 0;
                    mix(snapshot_hash,price); mix(snapshot_hash,qty);
                }, [&](std::uint64_t id, unsigned qty) {
                    mix(snapshot_hash,id); mix(snapshot_hash,qty); total += qty; ++seen;
                });
                if (total != expected) throw std::runtime_error("level quantity mismatch");
            }
            if (seen != b.size()) throw std::runtime_error("FIFO count mismatch");
        }
    }
    template<class M> void on(const M& message) {
        const unsigned loc = message.header.locate();
        if (selected && *selected != loc) return;
        Clock::time_point start;
        if constexpr (mode == Mode::latency) start = Clock::now();
        auto e = decode(message);
        ++updates;
        if constexpr (mode == Mode::parse) fields.feed(loc,e);
        else {
            auto& ptr = books[loc];
            if (!ptr) { ptr = std::make_unique<Book>(pool,width); ++count; }
            ptr->apply(e);
            if constexpr (mode != Mode::apply) {
                const auto q = ptr->quote();
                if constexpr (mode == Mode::latency) {
                    // 先让报价在终点前可用；避免优化器把取 BBO 延到读钟之后。
                    asm volatile("" : : "g"(q.bid), "g"(q.ask), "g"(q.bid_qty), "g"(q.ask_qty) : "memory");
                    const auto stop = Clock::now();
                    samples.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(stop-start).count());
                }
                mix(hash,q.bid); mix(hash,q.bid_qty); mix(hash,q.ask); mix(hash,q.ask_qty);
                if constexpr (mode == Mode::verify) {
                    mix(hash,ptr->size()); mix(hash,ptr->remaining(e.id));
                    if (e.kind == 'U') mix(hash,ptr->remaining(e.new_id));
                    if (updates % 6000000 == 0) checkpoint();
                }
            }
        }
    }
};

template<class Book, Mode mode>
void measure(Bytes file, std::optional<unsigned> select, unsigned w) {
    Run<Book,mode> run(w,select);
    if constexpr (mode == Mode::latency) run.samples.reserve(131072);
    const auto start = Clock::now();
    const auto frames = itch::Parser(file.data(),file.size()).parse(run);
    const double elapsed = std::chrono::duration<double>(Clock::now()-start).count();
    if constexpr (mode == Mode::verify) run.checkpoint();
    if constexpr (mode == Mode::parse) run.hash = run.fields.hash;
    // 过程吞吐模式也消费最终状态，遍历放在计时区间外。
    std::size_t live{}, moves{};
    for (const auto& b : run.books) if (b) { live += b->size(); moves += b->moves(); }
    double p50=0, p99=0, p999=0;
    if (!run.samples.empty()) {
        auto& v = run.samples;
        std::sort(v.begin(),v.end());
        auto p = [&](std::size_t n) { return v[(v.size()*n+999)/1000-1]; };
        p50=p(500); p99=p(990); p999=p(999);
    }
    rusage usage{};
    getrusage(RUSAGE_SELF,&usage);
    std::cout << std::fixed << std::setprecision(6) << elapsed << ',' << frames << ',' << run.updates
              << ',' << run.count << ',' << live << ',' << run.hash << ',' << run.snapshot_hash
              << ',' << run.checkpoints << ',' << moves << ',' << usage.ru_maxrss
              << ',' << p50 << ',' << p99 << ',' << p999 << '\n';
}

template<class Book>
void dispatch(std::string_view mode, Bytes bytes, std::optional<unsigned> loc, unsigned width) {
    if (mode == "parse") return measure<Book,Mode::parse>(bytes,loc,width);
    if (mode == "apply") return measure<Book,Mode::apply>(bytes,loc,width);
    if (mode == "bbo") return measure<Book,Mode::bbo>(bytes,loc,width);
    if (mode == "verify") return measure<Book,Mode::verify>(bytes,loc,width);
    if (mode == "latency" && loc) return measure<Book,Mode::latency>(bytes,loc,width);
    throw std::invalid_argument("expected parse/apply/bbo/verify or latency SYMBOL");
}
} // namespace

int main(int argc, char** argv) try {
    if (argc != 6) throw std::invalid_argument("FILE BOOK WIDTH MODE all|SYMBOL");
    const itch::fast::MappedFile file(argv[1]);
    const auto bytes = file.bytes();
    const std::string_view book = argv[2], mode = argv[4], scope = argv[5];
    const auto width = std::stoul(argv[3]);
    if (width > 4096 || width < 64 || !std::has_single_bit(width)) throw std::invalid_argument("bad width");
    std::optional<unsigned> loc;
    if (scope != "all") {
        loc = itch::fast::find_locate(bytes,scope);
        if (!loc) throw std::invalid_argument("unknown symbol");
    }
    // 各版本一律预触映射，排除首次建立文件页映射的差别。
    for (std::size_t i=0; i<bytes.size(); i+=4096)
        (void)*reinterpret_cast<const volatile std::byte*>(bytes.data()+i);
#ifdef COMPARE_UPSTREAM
    if (book == "itch5") dispatch<Original>(mode,bytes,loc,width);
#else
    using namespace itch::book;
    if (book == "native-parser" && mode == "parse") local_parse(bytes,loc);
    else if (book == "v1") dispatch<Local<v1::OrderBook>>(mode,bytes,loc,width);
    else if (book == "v2") dispatch<Local<v2::OrderBook>>(mode,bytes,loc,width);
    else if (book == "linked") dispatch<Local<v3::OrderBook<>>>(mode,bytes,loc,width);
    else if (book == "small4") dispatch<Local<v3::OrderBook<v3::SmallFour>>>(mode,bytes,loc,width);
    else if (book == "deque") dispatch<Local<v3::OrderBook<v3::Tombstones>>>(mode,bytes,loc,width);
    else if (book == "links") dispatch<Local<v3::OrderBook<v3::SeparateLinks>>>(mode,bytes,loc,width);
#endif
    else throw std::invalid_argument("unknown book for this binary");
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n'; return 1;
}
