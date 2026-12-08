#include "book_feed.hpp"
#include "fast_book.hpp"
#include "../../itch/mapped_file.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <iostream>
#include <limits>
#include <memory>
#include <numeric>
#include <pthread.h>
#include <sched.h>
#include <string>
#include <sys/resource.h>
#include <thread>
#include <time.h>
#include <unordered_map>
#include <vector>

#if defined(ITCH_CACHEGRIND)
#include <valgrind/cachegrind.h>
#endif

namespace {
using namespace itch::fast;
using U64 = std::uint64_t;

struct Options {
    std::string file, symbol;
    bool reference = false, simd = false, hints = false, peer = true;
    int passes = 1, warmup = 1, sample = 1, phase = 0, writer = -1, reader = -1;
};

int integer(std::string_view s) {
    int n{};
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), n);
    if (ec != std::errc{} || end != s.data() + s.size() || n < 0)
        throw std::invalid_argument("expected a nonnegative integer");
    return n;
}

Options options(int argc, char** argv) {
    if (argc < 3) throw std::invalid_argument(
        "itch_fast_replay FILE.itch SYMBOL [--reference] [--simd] [--hints] [--inline] "
        "[--passes N] [--warmup N] [--sample N] [--sample-phase N] [--writer CPU] [--reader CPU]");
    Options o{argv[1], argv[2]};
    for (int i = 3; i < argc; ++i) {
        const std::string_view k = argv[i];
        if (k == "--reference") o.reference = true;
        else if (k == "--simd") o.simd = true;
        else if (k == "--hints") o.hints = true;
        else if (k == "--inline") o.peer = false;
        else {
            if (++i == argc) throw std::invalid_argument("missing option value");
            const int n = integer(argv[i]);
            if (k == "--passes") o.passes = n;
            else if (k == "--warmup") o.warmup = n;
            else if (k == "--sample") o.sample = n;
            else if (k == "--sample-phase") o.phase = n;
            else if (k == "--writer") o.writer = n;
            else if (k == "--reader") o.reader = n;
            else throw std::invalid_argument("unknown option");
        }
    }
    if (!o.passes || (o.simd && !has_simd())) throw std::invalid_argument("invalid pass count or unavailable SIMD");
    return o;
}

void pin(int cpu) {
    if (cpu < 0) return;
    if (cpu >= CPU_SETSIZE) throw std::invalid_argument("invalid CPU");
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof(set), &set))
        throw std::runtime_error("could not set requested CPU affinity");
}

void idle() {
#if defined(__x86_64__)
    __builtin_ia32_pause();
#else
    std::this_thread::yield();
#endif
}

U64 now() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC_RAW, &t);
    return static_cast<U64>(t.tv_sec) * 1'000'000'000 + t.tv_nsec;
}

// 回放夹具在计时外确定价格区间和容量。接实时源时由启动配置给定，不需要预知未来消息。
struct Profile {
    std::uint16_t locate{};
    std::uint32_t low = UINT32_MAX, high = 0, tick = 0;
    std::size_t frames = 0, events = 0, peak = 0;
    std::vector<std::size_t> selected_frames;
};

Profile inspect(Bytes bytes, std::string_view symbol) {
    const auto locate = find_locate(bytes, symbol);
    if (!locate) throw std::runtime_error("missing stock directory");
    Profile p;
    p.locate = *locate;
    std::unordered_map<U64, std::uint32_t> live;
    std::optional<std::uint32_t> anchor;
    walk_frames(bytes, [&](Bytes frame) {
        ++p.frames;
        decode(frame, p.locate, [&](const Event& e) {
            ++p.events;
            p.selected_frames.push_back(p.frames);
            if (e.kind == 'A' || e.kind == 'F' || e.kind == 'U') {
                if (!anchor) anchor = e.price;
                p.tick = std::gcd(p.tick, std::max(*anchor, e.price) - std::min(*anchor, e.price));
                p.low = std::min(p.low, e.price);
                p.high = std::max(p.high, e.price);
                if (e.kind == 'U' && !live.erase(e.id)) throw std::runtime_error("unknown replace");
                if (!live.emplace(e.kind == 'U' ? e.new_id : e.id, e.shares).second)
                    throw std::runtime_error("duplicate add");
            } else if (e.kind == 'D') {
                if (!live.erase(e.id)) throw std::runtime_error("unknown delete");
            } else {
                auto& shares = live.at(e.id);
                if (e.shares == 0 || e.shares > shares) throw std::runtime_error("bad reduction");
                if ((shares -= e.shares) == 0) live.erase(e.id);
            }
            p.peak = std::max(p.peak, live.size());
        });
    });
    if (!p.events) throw std::runtime_error("no selected book updates");
    if (!p.tick) p.tick = 1;
    return p;
}

struct Results {
    std::vector<U64> published, observed;
    U64 writer_ns = 0, drained_ns = 0, retries = 0, faults = 0, switches = 0, digest = 0;
    L1Snapshot last{};
};

// 独立读线程仅在消费端采集 t2；序号配对在 join 后完成，不额外穿越通道传时间戳。
template<bool Simd, bool Hints, class BookLike>
void measure(Bytes bytes, const Profile& p, const Options& o, int pass, BookLike& book, Results& results) {
    auto pub = std::make_unique<Publisher<1024>>();
    const bool recorded = pass >= 0;
    const bool sampled = recorded && o.sample;
    const U64 first = sampled ? 1 + (U64(pass) + o.phase) % o.sample : UINT64_MAX;
    std::vector<U64> started(sampled ? p.events + 1 : 0), finished(started.size()), seen(started.size());
    U64 count = 0, consumed = 0, checksum = 0, full = 0, peer_end = 0;
    U64 next_start = first, next_read = first;
    U64 frame_number = 0;
    // 在计时外选择抽样位置，避免两笔 AAPL 中间的几千条其他股票也逐条读时钟。
    auto frame_for = [&](U64 seq) -> U64 { return seq <= p.events ? p.selected_frames[seq - 1] : UINT64_MAX; };
    U64 next_frame = frame_for(next_start);
    std::atomic<bool> ready{false}, peer_failed{false};
    std::exception_ptr peer_error;
    auto consume = [&](const PublishedEvent& e) {
        if (e.sequence == next_read) {
            seen[e.sequence] = now();
            next_read += o.sample;
        }
        if (e.sequence != consumed + 1) throw std::runtime_error("out-of-order publication");
        consumed = e.sequence;
        checksum = (checksum ^ e.update.id ^ e.remaining ^ e.levels[0].shares) * 1099511628211ull;
    };
    std::jthread reader;
    if (o.peer) {
        reader = std::jthread([&](std::stop_token stop) {
            try {
                pin(o.reader);
                ready.store(true, std::memory_order_release);
                while (consumed < p.events && !stop.stop_requested())
                    if (!pub->try_read(consume)) idle();
                peer_end = now();
            } catch (...) {
                peer_error = std::current_exception();
                peer_failed.store(true, std::memory_order_release);
                ready.store(true, std::memory_order_release);
            }
        });
        while (!ready.load(std::memory_order_acquire)) idle();
        if (peer_failed.load(std::memory_order_acquire)) std::rethrow_exception(peer_error);
    }
    rusage before{}, after{};
    getrusage(RUSAGE_THREAD, &before);
#ifdef ITCH_CACHEGRIND
    if (recorded) CACHEGRIND_START_INSTRUMENTATION;
#endif
    const auto wall = now();
    walk_frames(bytes, [&](Bytes frame) {
        const bool stamp = ++frame_number == next_frame;
        const U64 start = stamp ? now() : 0;
        auto status = on_frame<Simd, Hints>(frame, p.locate, book, *pub);
        if (status == FeedResult::ignored) return;
        while (status == FeedResult::full) {
            if (peer_failed.load(std::memory_order_acquire)) std::rethrow_exception(peer_error);
            ++full;
            idle();
            status = on_frame<Simd, Hints>(frame, p.locate, book, *pub);
        }
        ++count;
        if (stamp) {
            finished[count] = now();
            started[count] = start;
            next_start += o.sample;
            next_frame = frame_for(next_start);
        }
        if (!o.peer && !pub->try_read(consume)) throw std::runtime_error("missing publication");
    });
    const auto end = now();
#ifdef ITCH_CACHEGRIND
    if (recorded) CACHEGRIND_STOP_INSTRUMENTATION;
#endif
    getrusage(RUSAGE_THREAD, &after);
    if (count != p.events) throw std::runtime_error("producer count mismatch");
    if (reader.joinable()) reader.join();
    if (peer_error) std::rethrow_exception(peer_error);
    if (count != p.events || consumed != count) throw std::runtime_error("count mismatch");
    const auto snap = pub->latest();
    if (!snap || snap->sequence != count) throw std::runtime_error("invalid final snapshot");
    if (!recorded) return;
    if (pass && checksum != results.digest) throw std::runtime_error("digest changed across passes");
    results.digest = checksum;
    results.last = *snap;
    results.writer_ns += end - wall;
    results.drained_ns += std::max(end, peer_end) - wall;
    results.retries += full;
    results.faults += after.ru_minflt - before.ru_minflt + after.ru_majflt - before.ru_majflt;
    results.switches += after.ru_nvcsw - before.ru_nvcsw + after.ru_nivcsw - before.ru_nivcsw;
    if (sampled) {
        for (U64 seq = first; seq <= count; seq += o.sample) {
            if (seen[seq] < started[seq]) throw std::runtime_error("invalid timestamp pair");
            results.published.push_back(finished[seq] - started[seq]);
            results.observed.push_back(seen[seq] - started[seq]);
        }
    }
}

template<bool Simd, bool Hints>
Results run(Bytes bytes, const Profile& p, const Options& o) {
    Results r;
    for (int i = -o.warmup; i < o.passes; ++i) {
        if (o.reference) {
            itch::ReferenceBook book;
            measure<Simd, Hints>(bytes, p, o, i, book, r);
        } else {
            Book book(p.peak, p.low, p.high, p.tick);
            measure<Simd, Hints>(bytes, p, o, i, book, r);
        }
    }
    return r;
}

void quantiles(std::string_view name, std::vector<U64>& v) {
    std::cout << ",\"" << name << "\":";
    if (v.empty()) { std::cout << "null"; return; }
    std::sort(v.begin(), v.end());
    const auto quantile = [&](U64 per_mille) { return v[(v.size()*per_mille + 999)/1000 - 1]; };
    std::cout << "{\"p50\":" << quantile(500) << ",\"p99\":" << quantile(990)
              << ",\"p999\":" << quantile(999) << "}";
}
} // namespace

int main(int argc, char** argv) {
    try {
        const auto o = options(argc, argv);
        pin(o.writer);
        const auto map_start = now();
        const MappedFile file(o.file.c_str());
        const auto bytes = file.bytes();
        const auto map_end = now();
        const auto p = inspect(bytes, o.symbol);
        const auto inspected = now();
        const auto probe_clock = [] {
            std::vector<U64> cost(10001);
            for (auto& v : cost) { const auto t = now(); v = now() - t; }
            std::nth_element(cost.begin(), cost.begin()+5000, cost.end());
            return cost[5000];
        };
        const auto clock_ns = probe_clock();
        Results r = o.simd ? (o.hints ? run<true,true>(bytes,p,o) : run<true,false>(bytes,p,o))
                           : (o.hints ? run<false,true>(bytes,p,o) : run<false,false>(bytes,p,o));
        std::cout << "{\"mmap_ns\":" << map_end - map_start << ",\"inspect_ns\":" << inspected - map_end
                  << ",\"frames\":" << p.frames << ",\"updates\":" << p.events << ",\"passes\":" << o.passes
                  << ",\"capacity\":" << p.peak << ",\"min_price\":" << p.low << ",\"max_price\":" << p.high
                  << ",\"tick\":" << p.tick << ",\"samples\":" << r.published.size() << ",\"clock_pair_ns\":" << clock_ns
                  << ",\"writer_ns\":" << r.writer_ns << ",\"drained_ns\":" << r.drained_ns
                  << ",\"full_retries\":" << r.retries
                  << ",\"writer_faults\":" << r.faults << ",\"writer_switches\":" << r.switches
                  << ",\"digest\":" << r.digest << ",\"bid\":[" << r.last.bid_price << "," << r.last.bid_shares
                  << "],\"ask\":[" << r.last.ask_price << "," << r.last.ask_shares << "]";
        quantiles("publish_ns", r.published);
        quantiles("observe_ns", r.observed);
        std::cout << "}\n";
    } catch (const std::exception& e) {
        std::cerr << "replay failed: " << e.what() << '\n';
        return 1;
    }
}
