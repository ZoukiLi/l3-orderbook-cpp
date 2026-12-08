#pragma once
#include <functional>
#include <memory>
#include <semaphore>
#include <thread>
#include <utility>
#include <vector>

namespace util {
// One producer and one dedicated consumer per lane. OrderedPoolReplay waits
// for the previous batch on that lane before submitting another.
class FixedBatchWorkers {
    using Job = std::function<void()>;
    struct alignas(64) Slot {
        std::counting_semaphore<2> ready{0};
        Job next;
    };
    std::unique_ptr<Slot[]> slots_;
    std::vector<std::thread> workers_;

    static void consume(Slot& slot) {
        for (;;) {
            slot.ready.acquire();
            auto job = std::exchange(slot.next, {});
            if (!job) return;
            job();
        }
    }
    void stop_and_join() {
        // The extra permit is consumed after any final published job. The
        // producer is finished and no longer writes the slot.
        for (std::size_t i=0; i<workers_.size(); ++i) slots_[i].ready.release();
        for (auto& worker : workers_) worker.join();
    }
public:
    explicit FixedBatchWorkers(unsigned n) : slots_(std::make_unique<Slot[]>(n)) {
        workers_.reserve(n);
        try {
            for (unsigned i=0; i<n; ++i)
                workers_.emplace_back([this,i] { consume(slots_[i]); });
        } catch (...) {
            stop_and_join();
            throw;
        }
    }
    ~FixedBatchWorkers() { stop_and_join(); }
    void submit(unsigned lane, Job job) {
        slots_[lane].next=std::move(job);
        slots_[lane].ready.release();
    }
};
} // namespace util
