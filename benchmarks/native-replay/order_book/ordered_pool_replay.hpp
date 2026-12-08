#pragma once
#include "util/thread_pool.hpp"
#include "util/fixed_batch_workers.hpp"
#include "util/striped_batch_pool.hpp"
#include "market.hpp"
#include <exception>
#include <memory>
#include <semaphore>
#include <span>
#include <vector>

namespace itch::native {
enum class Scheduling { striped, fifo, fixed_fifo, fixed_slot };
// One producer feeds N logical lanes. Workers may take a batch from any lane.
// Each lane has two bounded buffers. Only one job per lane may touch its books.
class OrderedPoolReplay {
    struct Lane {
        unsigned id;
        Market market;
        // The producer appends while a worker mutates market and consumes active.
        alignas(64) std::vector<const std::byte*> filling;
        alignas(64) std::vector<const std::byte*> active;
        std::binary_semaphore idle{1};
        std::exception_ptr error;

        Lane(unsigned id, std::size_t batch, std::size_t capacity) : id(id), market(capacity) {
            filling.reserve(batch);
            active.reserve(batch);
        }
        template<class Executor> void submit(Executor& pool) {
            if (filling.empty()) return;
            idle.acquire();
            if (error) std::rethrow_exception(error);
            filling.swap(active);
            pool.submit(id, [this] {
                try {
                    constexpr std::size_t ahead = 12;
                    std::size_t i = 0;
                    for (; i + ahead < active.size(); ++i) {
                        market.prefetch(active[i + ahead]);
                        market.apply(active[i]);
                    }
                    for (; i < active.size(); ++i) market.apply(active[i]);
                } catch (...) { error = std::current_exception(); }
                active.clear();
                idle.release();
            });
        }
    };
    std::vector<std::unique_ptr<Lane>> lanes_;
    std::size_t batch_;
    std::array<std::uint16_t,65536> routing_;
    bool started_{};
    Scheduling scheduling_;

    class FifoExecutor {
        util::ThreadPool pool_;
    public:
        explicit FifoExecutor(unsigned n) : pool_(n) {}
        void submit(unsigned, std::function<void()> job) {
            if (!pool_.submit(std::move(job))) throw std::runtime_error("closed worker pool");
        }
    };
    class FixedFifoExecutor {
        std::vector<std::unique_ptr<FifoExecutor>> queues_;
    public:
        explicit FixedFifoExecutor(unsigned n) {
            for (unsigned i=0; i<n; ++i) queues_.push_back(std::make_unique<FifoExecutor>(1));
        }
        void submit(unsigned lane, std::function<void()> job) {
            queues_[lane]->submit(lane,std::move(job));
        }
    };
public:
    OrderedPoolReplay(unsigned workers, std::size_t batch, std::size_t capacity_per_lane, bool striped=true)
        : OrderedPoolReplay(workers,batch,capacity_per_lane,striped ? Scheduling::striped : Scheduling::fifo) {}
    OrderedPoolReplay(unsigned workers, std::size_t batch, std::size_t capacity_per_lane, Scheduling scheduling)
        : batch_(batch), scheduling_(scheduling) {
        if (!workers || workers > 65535 || !batch) throw std::invalid_argument("workers and batch must be positive");
        for (unsigned i = 0; i < workers; ++i)
            lanes_.push_back(std::make_unique<Lane>(i, batch, capacity_per_lane));
        for (unsigned loc=0; loc<routing_.size(); ++loc) routing_[loc]=loc % workers;
    }
    std::uint64_t replay(std::span<const std::byte> input) {
        if (started_) throw std::logic_error("one feed per replay");
        started_ = true;
        switch (scheduling_) {
        case Scheduling::striped: return run<util::StripedBatchPool>(input);
        case Scheduling::fifo: return run<FifoExecutor>(input);
        case Scheduling::fixed_fifo: return run<FixedFifoExecutor>(input);
        case Scheduling::fixed_slot: return run<util::FixedBatchWorkers>(input);
        }
        throw std::logic_error("unknown scheduling mode");
    }
private:
    template<class Executor>
    std::uint64_t run(std::span<const std::byte> input) {
        std::uint64_t frames;
        {
            Executor workers(lanes_.size());
            frames = fast::visit_order_frames(input,[&](const std::byte* p, std::uint16_t loc) {
#ifdef BENCH_LATENCY
                latency::route(p);
#endif
                auto& lane = *lanes_[routing_[loc]];
                lane.filling.push_back(p);
                if (lane.filling.size() == batch_) lane.submit(workers);
            });
            for (auto& lane : lanes_) lane->submit(workers);
        } // Drain and join on success, parsing errors and task-submission errors.
        for (const auto& lane : lanes_) if (lane->error) std::rethrow_exception(lane->error);
        return frames;
    }
public:
    auto* book(std::uint16_t locate) const { return lanes_[locate % lanes_.size()]->market.book(locate); }
    std::uint64_t updates() const {
        std::uint64_t total = 0;
        for (const auto& lane : lanes_) total += lane->market.updates();
        return total;
    }
};
} // namespace itch::native
