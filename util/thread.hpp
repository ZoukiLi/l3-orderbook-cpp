#pragma once

#include <atomic>
#include <cerrno>
#include <functional>
#include <iostream>
#include <pthread.h>
#include <sched.h>
#include <string_view>
#include <thread>
#include <utility>

namespace util::detail {

inline int pin_current_thread(int cpu_id) noexcept {
    if (cpu_id < 0 || cpu_id >= CPU_SETSIZE) {
        return EINVAL;
    }

    // 把允许列表设成只含一个 CPU，再让 Linux 应用到当前线程。
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(cpu_id, &cpuset);
    return pthread_setaffinity_np(pthread_self(), sizeof(cpuset), &cpuset);
}

}  // namespace util::detail

namespace util {

// 传 -1 时沿用继承的 CPU 亲和性。绑核失败返回 nullptr，成功时由调用者 join() 后 delete。
template <class Function, class... Args>
std::thread* start_thread(int cpu_id, std::string_view name,
                          Function&& function, Args&&... args) noexcept {
    if (cpu_id == -1) {
        return new std::thread(std::forward<Function>(function), std::forward<Args>(args)...);
    }

    // 工作线程在启动时只设置一个标志，发布后不再使用这两个局部变量。
    std::atomic<bool> running{false};
    std::atomic<bool> failed{false};
    auto entry = [cpu_id, &running, &failed]<class Task, class... Inputs>(
                     Task&& task, Inputs&&... inputs) {
        if (detail::pin_current_thread(cpu_id) != 0) {
            failed.store(true, std::memory_order_release);
            return;
        }

        // 绑核完成后调用任务，转发 std::thread 交给入口的参数。
        running.store(true, std::memory_order_release);
        std::invoke(std::forward<Task>(task), std::forward<Inputs>(inputs)...);
    };

    // std::thread 负责保存任务和参数，工作线程从它持有的对象调用。
    auto* worker = new std::thread{
        entry, std::forward<Function>(function), std::forward<Args>(args)...
    };

    // 启动阶段轮询结果，未就绪时让出调度机会。
    while (!running.load(std::memory_order_acquire) && !failed.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    // 失败的线程由启动函数回收，调用者只需判断返回值。
    if (failed.load(std::memory_order_acquire)) {
        worker->join();
        delete worker;
        std::cerr << name << ": failed to pin to CPU " << cpu_id << '\n';
        return nullptr;
    }
    return worker;
}

}  // namespace util
