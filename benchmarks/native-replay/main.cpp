#include "itch/mapped_file.hpp"
#ifdef REPLAY_REFERENCE
#include <itch/sharded_replay.hpp>
#else
#include "order_book/ordered_pool_replay.hpp"
#endif
#ifdef BENCH_PERF
#include "bench/perf_control.hpp"
#endif
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <sys/resource.h>
#include <string_view>

namespace {
using Bytes = std::span<const std::byte>;

#ifndef REPLAY_REFERENCE
struct DirectReplay : itch::native::Market {
    using Market::Market;
    std::uint64_t replay(Bytes data) {
        return itch::fast::visit_order_frames(data,[this](const std::byte* p, std::uint16_t){apply(p);});
    }
};
#endif
unsigned bounded_arg(std::string_view text, unsigned minimum, unsigned maximum) {
    unsigned n{};
    const auto end = text.data() + text.size();
    auto [p, ec] = std::from_chars(text.data(), end, n);
    if (ec != std::errc{} || p != end || n < minimum || n > maximum)
        throw std::invalid_argument("out of range: "+std::string(text));
    return n;
}

struct Summary {
    std::uint64_t books{}, orders{}, digest{};
    void mix(std::uint64_t x) { digest = (digest ^ x) * UINT64_C(1099511628211); }
    template<class Market> void collect(const Market& market) {
        for (unsigned loc=0; loc<65536; ++loc) {
            const auto* book = market.book(loc);
            if (!book) continue;
            ++books;
            mix(loc);
#ifdef REPLAY_REFERENCE
            orders += book->order_count();
#else
            orders += book->size();
#endif
            for (char side : {'B','S'}) {
                mix(side);
#ifdef REPLAY_REFERENCE
                auto levels = book->depth(static_cast<itch::Side>(side));
                if (side=='B') std::reverse(levels.begin(), levels.end());
                for (const auto& level : levels) {
                    mix(level.price); mix(level.level->shares);
                    for (auto* p=level.level->head; p; p=p->next) {mix(p->reference); mix(p->shares);}
                }
#else
                for (const auto& level : book->levels(side)) {
                    mix(level.price); mix(level.shares);
                    for (const auto& order : book->orders_at(side,level.price)) { mix(order.id); mix(order.shares); }
                }
#endif
            }
        }
    }
};
template<class Replay>
void measure(Replay& replay, Bytes data) {
    using Clock = std::chrono::steady_clock;
    rusage before{}, after{};
    getrusage(RUSAGE_SELF, &before);
#ifdef BENCH_PERF
    perf_command("enable\n");
#endif
    const auto start = Clock::now();
#ifdef REPLAY_REFERENCE
    const auto frames=replay.replay(data.data(),data.size());
#else
    const auto frames=replay.replay(data);
#endif
    const double sec = std::chrono::duration<double>(Clock::now()-start).count();
#ifdef BENCH_PERF
    perf_command("disable\n");
#endif
    getrusage(RUSAGE_SELF, &after);
    auto cpu_seconds = [](const rusage& u) {
        return u.ru_utime.tv_sec + u.ru_stime.tv_sec +
               1e-6 * (u.ru_utime.tv_usec + u.ru_stime.tv_usec);
    };
#ifdef REPLAY_REFERENCE
    const auto stats=replay.stats();
    if (stats.anomalies()) throw std::runtime_error("reference encountered an anomalous order");
    const auto updates=stats.order_messages();
#else
    const auto updates=replay.updates();
#endif
    Summary summary;
    summary.collect(replay);
    std::cout << std::fixed << std::setprecision(6) << sec << ',' << frames << ',' << updates << ','
              << summary.books << ',' << summary.orders << ',' << summary.digest << ','
              << cpu_seconds(after)-cpu_seconds(before) << ',' << after.ru_nvcsw-before.ru_nvcsw
              << ',' << after.ru_nivcsw-before.ru_nivcsw << ',' << after.ru_maxrss;
    std::cout<<'\n';
}
} // namespace

int main(int argc, char** argv) try {
    if (argc!=5) throw std::invalid_argument("FILE MODE WORKERS BATCH");
    const std::string_view engine=argv[2];
    const bool direct=engine=="direct";
    const unsigned workers=bounded_arg(argv[3],direct?0:1,direct?0:64);
    const unsigned batch=bounded_arg(argv[4],1,65536);
    itch::fast::MappedFile input(argv[1]); auto data=input.bytes();
    for (std::size_t i=0;i<data.size();i+=4096) (void)*reinterpret_cast<const volatile std::byte*>(data.data()+i);
#ifdef BENCH_LATENCY
    const char* seed=std::getenv("BENCH_SAMPLE_SEED");
    const char* sample_path=std::getenv("BENCH_SAMPLE_FILE");
    if (!seed || !sample_path) throw std::invalid_argument("set BENCH_SAMPLE_SEED and BENCH_SAMPLE_FILE");
    latency::init(data.data(),data.size(),std::stoull(seed));
#endif
#ifdef REPLAY_REFERENCE
    if (engine!="fixed") throw std::invalid_argument("expected fixed for itch5 reference");
    itch::OrderPool pool;
    itch::ShardedReplay replay(pool,workers);
    measure(replay,data);
#else
    constexpr std::size_t capacity=1U<<20;
    if (direct) { DirectReplay replay(capacity); measure(replay,data); }
    else {
        using itch::native::Scheduling;
        Scheduling scheduling;
        if (engine=="striped") scheduling=Scheduling::striped;
        else if (engine=="fifo") scheduling=Scheduling::fifo;
        else if (engine=="fixed-fifo") scheduling=Scheduling::fixed_fifo;
        else if (engine=="fixed-slot") scheduling=Scheduling::fixed_slot;
        else throw std::invalid_argument("expected direct, fifo, striped, fixed-fifo or fixed-slot");
        auto per_lane=capacity/workers;
#ifdef REPLAY_SETUP_TIMER
        const auto setup_begin=std::chrono::steady_clock::now();
#endif
        itch::native::OrderedPoolReplay replay(workers,batch,per_lane,scheduling);
#ifdef REPLAY_SETUP_TIMER
        const auto setup_ns=std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now()-setup_begin).count();
        std::cerr<<"setup_ns="<<setup_ns<<'\n';
#endif
        measure(replay,data);
    }
#endif
#ifdef BENCH_LATENCY
    latency::save(sample_path,direct);
#endif
} catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
