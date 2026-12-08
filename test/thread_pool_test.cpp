#include "util/thread_pool.hpp"

#include <array>
#include <atomic>
#include <iostream>
#include <latch>

int main() {
    std::array<std::atomic<int>, 8> executions{};
    std::latch workers_started(2);
    std::latch release_workers(1);
    bool all_accepted = true;
    bool accepted_after_close;
    {
        util::ThreadPool pool(2);

        // 让两个工作线程都停在任务内部；此时主线程仍能向公共队列提交。
        for (int i = 0; i < 2; ++i) {
            const bool accepted = pool.submit([&] {
                workers_started.count_down();
                release_workers.wait();
            });
            if (!accepted) {
                release_workers.count_down();
                return 1;
            }
        }
        workers_started.wait();

        // 关闭时这八项仍在排队，析构返回后逐项检查有没有漏跑或重复执行。
        for (std::size_t i = 0; i < executions.size(); ++i) {
            if (!pool.submit([&, i] { ++executions[i]; })) all_accepted = false;
        }
        pool.close();
        accepted_after_close = pool.submit([] {});
        release_workers.count_down();
    }

    if (!all_accepted || accepted_after_close) return 1;
    for (const auto& count : executions) {
        if (count != 1) return 1;
    }
    std::cout << "2 workers, 8 queued tasks completed once, late submission rejected\n";
}
