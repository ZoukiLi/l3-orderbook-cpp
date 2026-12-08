#include "v1/matching_engine.hpp"
#include "v2/engine.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <charconv>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <random>
#include <string_view>
#include <vector>

using namespace matcher;

namespace {
using Clock = std::chrono::steady_clock;
enum class Path { add, cancel, partial, sweep };
constexpr std::array names{"add", "cancel", "partial", "sweep"};
struct Request { Path path; LimitOrder order; };
using Samples = std::array<std::vector<std::int64_t>, names.size()>;

// 每个块从空簿开始：32 档 × 4 张，每张 2 手。买卖镜像轮流回放。
std::vector<Request> workload(Side maker) {
    std::vector<Request> requests;
    const Side taker = maker == Side::buy ? Side::sell : Side::buy;
    for (int level = 0; level < 32; ++level) {
        const Price price = maker == Side::buy ? 10000 - level : 10000 + level;
        for (unsigned pos = 0; pos < 4; ++pos) {
            const OrderId id = 1 + 4 * level + pos;
            requests.push_back({Path::add, {1, id, maker, price, 2}});
        }
    }
    // 各档撤第二张，再做一次部分成交、十六次跨档，每块结束时簿恰好清空。
    for (unsigned level = 0; level < 32; ++level)
        requests.push_back({Path::cancel, {1, 2 + 4 * level, maker, 0, 0}});
    const Price limit = maker == Side::buy ? 9969 : 10031;
    requests.push_back({Path::partial, {2, 1, taker, limit, 1}});
    for (unsigned i = 0; i < 16; ++i)
        requests.push_back({Path::sweep, {2, i + 2, taker, limit, i == 0 ? 11u : 12u}});
    return requests;
}

struct Counts { std::uint64_t reports{}, updates{}; };
using Workload = std::array<std::vector<Request>, 2>;

// 只改变同档深度和撤单顺序。每块同价挂满 512 单，以固定随机排列全部撤掉。
std::vector<Request> deep_workload(Side side) {
    constexpr unsigned depth = 512;
    std::vector<unsigned> ids(depth);
    std::iota(ids.begin(), ids.end(), 1);
    std::vector<Request> input;
    for (auto id : ids) input.push_back({Path::add, {1, id, side, 10000, 2}});
    std::mt19937 rng(817);
    std::shuffle(ids.begin(), ids.end(), rng);
    for (auto id : ids) input.push_back({Path::cancel, {1, id, side, 0, 0}});
    return input;
}

// owned 返回独立结果；reuse 引用调用方的缓冲，覆盖前已经消费完上一笔。
template<bool reuse, class Engine>
decltype(auto) dispatch(Engine& engine, const Request& request, MatchResult& buffer) {
    const auto& order = request.order;
    if constexpr (reuse) {
        if (request.path == Path::cancel) engine.cancel(order.client, order.client_order, buffer);
        else engine.submit(order, buffer);
        return (buffer);
    } else {
        return request.path == Path::cancel ? engine.cancel(order.client, order.client_order)
                                             : engine.submit(order);
    }
}

// 吞吐模式只在整批前后读钟。延迟模式单独执行，每次只包围 submit/cancel。
template<bool timed_requests, bool reuse, class Engine>
Counts replay(Engine& engine, const Workload& input, unsigned count, Samples& samples, MatchResult& buffer) {
    Counts counts;
    for (unsigned block = 0; block < count; ++block) {
        for (const auto& request : input[block % 2]) {
            Clock::time_point start;
            if constexpr (timed_requests) start = Clock::now();
            decltype(auto) result = dispatch<reuse>(engine, request, buffer);
            if constexpr (timed_requests) {
                const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start);
                samples[static_cast<unsigned>(request.path)].push_back(elapsed.count());
            }
            counts.reports += result.reports.size();
            counts.updates += result.updates.size();
        }
    }
    return counts;
}

void check(Counts counts, unsigned count, bool deep) {
    if (counts.reports != (deep ? 1024ULL : 371ULL) * count ||
        counts.updates != (deep ? 1024ULL : 354ULL) * count) {
        std::cerr << "Unexpected event totals: " << counts.reports << ' ' << counts.updates << '\n';
        std::exit(1);
    }
}

void print_latency(std::string_view path, std::vector<std::int64_t>& ns) {
    std::sort(ns.begin(), ns.end());
    const auto rank = [&](std::size_t pct) { return ns[(ns.size() * pct + 99) / 100 - 1]; };
    std::cout << path << " n=" << ns.size() << " p50_ns=" << rank(50) << " p99_ns=" << rank(99) << '\n';
}
template<class Engine, bool reuse>
int measure(const Workload& input, bool deep, unsigned blocks, bool latency) {
    Engine engine;
    MatchResult buffer;
    Samples samples;
    check(replay<false, reuse>(engine, input, 200, samples, buffer), 200, deep);
    if (!latency) {
        const auto start = Clock::now();
        const auto counts = replay<false, reuse>(engine, input, blocks, samples, buffer);
        const auto duration = std::chrono::duration<double>(Clock::now() - start).count();
        check(counts, blocks, deep);
        const auto requests = blocks * input.front().size();
        std::cout << std::fixed << std::setprecision(2) << "requests=" << requests
                  << " reports=" << counts.reports << " updates=" << counts.updates
                  << " ns/request=" << duration * 1e9 / requests << " requests/s=" << requests / duration << '\n';
        return 0;
    }

    // 为样本预留空间，并单独给出相邻两次读钟的成本。原始延迟不做减法。
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto per_block = std::count_if(input.front().begin(), input.front().end(),
            [i](const Request& r) { return static_cast<std::size_t>(r.path) == i; });
        samples[i].reserve(blocks * per_block);
    }
    std::vector<std::int64_t> clock_cost(10000);
    for (auto& ns : clock_cost) {
        const auto start = Clock::now();
        ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    }
    check(replay<true, reuse>(engine, input, blocks, samples, buffer), blocks, deep);
    print_latency("clock_pair", clock_cost);
    for (std::size_t i = 0; i < samples.size(); ++i)
        if (!samples[i].empty()) print_latency(names[i], samples[i]);
    return 0;
}

// 计时外逐笔比较每个字段，覆盖挂单优先级、市场单号、拒绝原因和事件顺序。
void verify(const Workload& input, unsigned blocks) {
    MatchingEngine reference;
    v2::Engine<> candidate;
    MatchResult expected, actual;
    for (unsigned block = 0; block < blocks; ++block) {
        for (const auto& request : input[block % 2]) {
            dispatch<true>(reference, request, expected);
            dispatch<true>(candidate, request, actual);
            if (actual.reports != expected.reports || actual.updates != expected.updates) {
                std::cerr << "Mismatch block=" << block << " id=" << request.order.client_order << '\n';
                std::exit(1);
            }
        }
    }
    std::cout << "verified_requests=" << blocks * input.front().size() << '\n';
}
}  // namespace

int main(int argc, char** argv) {
    const std::string_view mode = argc > 1 ? argv[1] : "";
    const std::string_view variant = argc > 2 ? argv[2] : MATCHER_BENCH_DEFAULT;
    const std::string_view scenario = argc > 3 ? argv[3] : "mixed";
    const bool deep = scenario == "deep";
    unsigned blocks = deep ? 1000 : 6000;
    if (argc == 5) {
        const std::string_view arg = argv[4];
        const auto [end, ec] = std::from_chars(arg.data(), arg.data() + arg.size(), blocks);
        if (ec != std::errc{} || end != arg.data() + arg.size() || !blocks) return 2;
    }
    if (argc > 5 || (!deep && scenario != "mixed") ||
        (mode != "verify" && mode != "throughput" && mode != "latency")) {
        std::cerr << "usage: matcher_bench throughput|latency|verify [v1|reuse|linked|hash|v2] [mixed|deep] [blocks]\n";
        return 2;
    }
    auto make_input = deep ? deep_workload : workload;
    const Workload input{make_input(Side::buy), make_input(Side::sell)};
    if (mode == "verify") { verify(input, blocks); return 0; }
    const bool latency = mode == "latency";
    if (variant == "v1") return measure<MatchingEngine, false>(input, deep, blocks, latency);
    if (variant == "reuse") return measure<MatchingEngine, true>(input, deep, blocks, latency);
    if (variant == "linked") return measure<v2::Engine<false, false>, true>(input, deep, blocks, latency);
    if (variant == "hash") return measure<v2::Engine<false>, true>(input, deep, blocks, latency);
    if (variant == "v2") return measure<v2::Engine<>, true>(input, deep, blocks, latency);
    std::cerr << "Unknown variant: " << variant << '\n';
    return 2;
}
