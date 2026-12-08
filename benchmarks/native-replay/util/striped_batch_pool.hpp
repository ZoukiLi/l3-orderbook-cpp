#pragma once

#include <atomic>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <semaphore>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace util {

// The parser submits complete batches. There is one FIFO per logical lane,
// but any worker can consume any FIFO. The replay layer orders each lane.
class StripedBatchPool {
    using Job = std::function<void()>;
    struct alignas(64) Queue {
        std::mutex mutex;
        std::deque<Job> jobs;
    };

    std::vector<Queue> queues_;
    std::counting_semaphore<> ready_{0};
    std::atomic<bool> stopping_{false};
    std::vector<std::thread> workers_;

    Job take(std::size_t& cursor) {
        for (std::size_t i = 0; i < queues_.size(); ++i) {
            auto& queue = queues_[cursor];
            if (++cursor == queues_.size()) cursor = 0;
            std::lock_guard lock(queue.mutex);
            if (!queue.jobs.empty()) {
                Job job = std::move(queue.jobs.front());
                queue.jobs.pop_front();
                return job;
            }
        }
        return {};
    }

    void work(std::size_t cursor) {
        for (;;) {
            ready_.acquire();
            // Retain this permit if a concurrent worker took the observed job
            // and a producer published its replacement behind our scan cursor.
            for (;;) {
                const bool closing = stopping_.load(std::memory_order_acquire);
                if (auto job = take(cursor)) {
                    job();
                    break;
                }
                if (closing) return;
            }
        }
    }

    void close_and_join() {
        stopping_.store(true, std::memory_order_release);
        ready_.release(static_cast<std::ptrdiff_t>(workers_.size()));
        for (auto& worker : workers_) worker.join();
    }

public:
    explicit StripedBatchPool(unsigned workers) : queues_(workers) {
        if (!workers) throw std::invalid_argument("at least one worker required");
        workers_.reserve(workers);
        try {
            for (unsigned i = 0; i < workers; ++i) {
                workers_.emplace_back([this, i] { work(i); });
            }
        } catch (...) {
            close_and_join();
            throw;
        }
    }
    ~StripedBatchPool() { close_and_join(); }

    // As with the other replay backends, jobs capture and report their own errors.
    void submit(unsigned lane, Job job) {
        if (!job) throw std::invalid_argument("empty batch job");
        auto& queue = queues_.at(lane);
        {
            std::lock_guard lock(queue.mutex);
            queue.jobs.push_back(std::move(job));
        }
        ready_.release();
    }
};
} // namespace util
