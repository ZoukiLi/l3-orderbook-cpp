#pragma once

#include <condition_variable>
#include <cstddef>
#include <functional>
#include <mutex>
#include <queue>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace util {

// 固定数量的工作线程共用一个 FIFO；任务可以按不同于出队的顺序完成。
class ThreadPool {
public:
    explicit ThreadPool(std::size_t worker_count) {
        if (worker_count == 0) throw std::invalid_argument("thread pool needs a worker");
        workers_.reserve(worker_count);
        try {
            for (std::size_t i = 0; i < worker_count; ++i) {
                workers_.emplace_back([this] { run(); });
            }
        } catch (...) {
            // 创建线程中途失败时，已经启动的线程也要唤醒并回收。
            close_and_join();
            throw;
        }
    }

    // 由拥有池的外部线程析构；返回时，已接收的任务都已完成。
    ~ThreadPool() { close_and_join(); }

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    // 任务须可调用，异常由任务自己处理。多个生产者可并发提交。
    [[nodiscard]] bool submit(std::function<void()> task) {
        {
            std::lock_guard lock(mutex_);
            if (closed_) return false;
            tasks_.push(std::move(task));
        }
        ready_.notify_one();
        return true;
    }

    // 停止接收新任务，工作线程继续处理队列里已有的任务。
    void close() {
        {
            std::lock_guard lock(mutex_);
            closed_ = true;
        }
        ready_.notify_all();
    }

private:
    void run() {
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock lock(mutex_);
                ready_.wait(lock, [this] { return closed_ || !tasks_.empty(); });
                if (tasks_.empty()) return;  // 唤醒条件成立且队列为空，说明已经关闭。
                task = std::move(tasks_.front());
                tasks_.pop();
            }
            task();  // 在锁外执行，其他线程可以同时提交或领取任务。
        }
    }

    void close_and_join() {
        close();
        for (auto& worker : workers_) worker.join();
    }

    std::mutex mutex_;
    std::condition_variable ready_;
    std::queue<std::function<void()>> tasks_;
    bool closed_ = false;
    std::vector<std::thread> workers_;
};

}  // namespace util
