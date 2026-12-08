#include "util/memory/lane_slot_pool.hpp"
#include "util/fixed_batch_workers.hpp"
#include "util/striped_batch_pool.hpp"
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <thread>

namespace {
void require(bool value) { if (!value) std::abort(); }
struct alignas(64) Node {
    static inline std::atomic<int> live{0};
    unsigned value{};
    Node() noexcept { ++live; }
    ~Node() { --live; }
};
void pool_handoff() {
    util::LaneSlotPool<Node> pool(2);
    auto* first=pool.create();
    auto* second=pool.create();
    require(first!=second && reinterpret_cast<std::uintptr_t>(first)%alignof(Node)==0);
    bool exhausted=false;
    try { (void)pool.create(); } catch(const std::bad_alloc&) { exhausted=true; }
    require(exhausted);
    first->value=17;
    std::thread consumer([&] { require(first->value==17); pool.destroy(first); });
    consumer.join(); // Hand ownership of the whole lane back to this thread.
    auto* reused=pool.create();
    require(reused==first && reused->value==0 && Node::live==2);
    pool.destroy(reused);
    pool.destroy(second);
    require(Node::live==0);
}
void drain() {
    constexpr unsigned tasks=4096;
    std::array<std::atomic<unsigned>,tasks> seen{};
    {
        util::StripedBatchPool pool(4);
        for (unsigned i=0;i<tasks;++i)
            pool.submit(i%4,[&,i] { ++seen[i]; });
    }
    for(const auto& count:seen) require(count==1);
}
void fixed_owners() {
    constexpr unsigned lanes=4;
    std::array<std::thread::id,lanes> owners{};
    std::array<unsigned,lanes> completed{};
    std::array<std::binary_semaphore,lanes> idle{std::binary_semaphore{1},
        std::binary_semaphore{1},std::binary_semaphore{1},std::binary_semaphore{1}};
    {
        util::FixedBatchWorkers workers(lanes);
        for (unsigned round=0;round<32;++round) {
            for (unsigned i=0;i<lanes;++i) {
                idle[i].acquire();
                workers.submit(i,[&,i,round] {
                    auto id=std::this_thread::get_id();
                    if (!round) owners[i]=id;
                    require(owners[i]==id && completed[i]++==round);
                    idle[i].release();
                });
            }
        }
    }
    for (unsigned i=0;i<lanes;++i) {
        require(completed[i]==32);
        for (unsigned j=0;j<i;++j) require(owners[i]!=owners[j]);
    }
}
}
int main() {
    pool_handoff();
    drain();
    fixed_owners();
    util::StripedBatchPool empty(1);
}
