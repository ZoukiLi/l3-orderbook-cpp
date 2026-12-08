#include "fast_book.hpp"

#include <chrono>
#include <iostream>
#include <string_view>
#include <unordered_map>

namespace {

using Clock = std::chrono::steady_clock;
using itch::fast::detail::OrderHash;
using itch::fast::detail::OrderIndex;

// 每个进程输出一行；构建、预填充、预热和校验都在测量区外。
template <class Work>
void measure(std::size_t operations, std::uint64_t expected, Work&& work) {
    const auto start = Clock::now();
    const std::uint64_t checksum = work();
    const auto end = Clock::now();
    if (checksum != expected) throw std::runtime_error("structure checksum mismatch");
    std::cout << operations << ',' << std::chrono::duration_cast<std::chrono::nanoseconds>(end-start).count()
              << ',' << checksum << '\n';
}

// 人工隔离“最优档撤空后找下一档”的代价。64 个卖档由高到低加入，再由低到高删除，
// 每次改簿都查询 L1。两个二进制只切换查找相邻价档的方法，使用同样大小的价格空间。
void ladder_probe(std::uint32_t distance) {
    constexpr unsigned count = 64, rounds = 2048, low = 100;
    if (distance == 0 || distance > 4096) throw std::invalid_argument("distance must be 1..4096");
    itch::fast::Book book(count, low, low + (count - 1) * 4096, 1);
    std::uint64_t next_id = 0;
    auto cycle = [&] {
        std::uint64_t sum = 0;
        const auto base = next_id;
        next_id += count;
        for (unsigned i = count; i-- != 0;) {
            book.add(base+i, 'S', low+i*distance, 1);
            const auto top = book.best().ask.value();
            sum += top.price + top.shares;
        }
        for (unsigned i = 0; i < count; ++i) {
            book.erase(base+i);
            if (auto top = book.best().ask) sum += top->price + top->shares;
        }
        return sum;
    };
    std::uint64_t expected_round = low + 1;
    for (unsigned i = 1; i < count; ++i) expected_round += 2 * (low + i*distance + 1);
    for (unsigned i = 0; i < 64; ++i)
        if (cycle() != expected_round) throw std::runtime_error("ladder warmup mismatch");
    measure(2ULL * count * rounds, rounds * expected_round, [&] {
        std::uint64_t sum = 0;
        for (unsigned i = 0; i < rounds; ++i) sum += cycle();
        return sum;
    });
}

constexpr unsigned index_size = 16384, requests = 1u << 20;

// 固定种子提前生成合法的 ID 操作流。每次改号都保留原池下标；命中查询作独立对照。
struct Action {
    std::uint64_t id, next_id;
};
struct Trace {
    std::vector<Action> actions;
    std::uint64_t checksum = 0;

    explicit Trace(bool churn) {
        std::vector<std::uint64_t> ids(index_size);
        for (unsigned i = 0; i < index_size; ++i) ids[i] = i;
        std::uint32_t random = 123456789;
        actions.reserve(requests);
        for (unsigned i = 0; i < requests; ++i) {
            random ^= random << 13;
            random ^= random >> 17;
            random ^= random << 5;
            const auto slot = random % index_size;
            const std::uint64_t new_id = index_size + i;
            actions.push_back({ids[slot], new_id});
            checksum += slot;
            if (churn) ids[slot] = new_id;
        }
    }
};

struct Flat {
    OrderIndex map{index_size};
    void seed(unsigned id) { map.put(map.locate(id), id, id); }
    template <bool churn>
    unsigned apply(Action a) {
        const auto old = map.locate(a.id);
        const auto value = map.at(old);
        if constexpr (churn) {
            map.put(map.locate(a.next_id), a.next_id, value);
            map.erase(old);
        }
        return value;
    }
};

// 同一哈希函数、同一装载率目标。reuse 对照用 C++17 节点句柄做替单，隔离节点分配。
template <bool reuse>
struct Std {
    std::unordered_map<std::uint64_t, unsigned, OrderHash> map;
    Std() { map.max_load_factor(0.5f); map.reserve(index_size); }
    void seed(unsigned id) { map.emplace(id, id); }
    template <bool churn>
    unsigned apply(Action a) {
        const auto old = map.find(a.id);
        const auto value = old->second;
        if constexpr (churn && reuse) {
            auto node = map.extract(old);
            node.key() = a.next_id;
            map.insert(std::move(node));
        } else if constexpr (churn) {
            map.erase(old);
            map.emplace(a.next_id, value);
        }
        return value;
    }
};

template <typename Table, bool churn>
void id_probe() {
    Trace trace(churn);
    const auto run = [&](Table& t) {
        std::uint64_t sum = 0;
        for (const auto& a : trace.actions) sum += t.template apply<churn>(a);
        return sum;
    };
    // 预热和正式实例分别从相同 ID 集合开始。访问过全部输入页，计时只做查表或替换。
    for (int iteration = 0; iteration < 2; ++iteration) {
        Table table;
        for (unsigned i = 0; i < index_size; ++i) table.seed(i);
        if (iteration == 1) measure(trace.actions.size(), trace.checksum, [&] { return run(table); });
        else if (run(table) != trace.checksum) throw std::runtime_error("index warmup mismatch");
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) { std::cerr << "ladder DISTANCE | flat/std/node lookup/churn\n"; return 2; }
    const std::string_view mode = argv[1], variant = argv[2];
    if (mode == "ladder") ladder_probe(std::stoul(argv[2]));
    else if (mode == "flat" && variant == "lookup") id_probe<Flat, false>();
    else if (mode == "flat" && variant == "churn") id_probe<Flat, true>();
    else if (mode == "std" && variant == "lookup") id_probe<Std<false>, false>();
    else if (mode == "std" && variant == "churn") id_probe<Std<false>, true>();
    else if (mode == "node" && variant == "churn") id_probe<Std<true>, true>();
    else { std::cerr << "unknown probe\n"; return 2; }
}
