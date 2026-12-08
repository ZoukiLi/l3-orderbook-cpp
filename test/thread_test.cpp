#include "util/thread.hpp"

#include <iostream>
#include <pthread.h>
#include <sched.h>
#include <string_view>

using namespace std::string_view_literals;

int main() {
    // 不绑核，传入两个整数。join() 返回后再读取工作线程写的结果。
    int sum = 0;
    auto* unpinned = util::start_thread(-1, "sum"sv, [&sum](int a, int b) { sum = a + b; }, 12, 21);
    unpinned->join();
    delete unpinned;
    if (sum != 33) {
        std::cerr << "unexpected sum: " << sum << '\n';
        return 1;
    }
    std::cout << "unpinned: 12 + 21 = " << sum << '\n';

    // CPU_SETSIZE 超出掩码可表示的范围。绑核失败后，任务应被跳过，主线程继续运行。
    bool invalid_task_ran = false;
    auto* invalid = util::start_thread(CPU_SETSIZE, "invalid-affinity"sv,
                                       [&invalid_task_ran] { invalid_task_ran = true; });
    if (invalid != nullptr) {
        invalid->join();
        delete invalid;
        std::cerr << "expected nullptr for invalid CPU\n";
        return 1;
    }
    if (invalid_task_ran) {
        std::cerr << "task ran despite affinity failure\n";
        return 1;
    }
    std::cout << "invalid CPU: worker stopped, caller continues\n";

    // 从当前线程的允许列表挑一个 CPU，避免写死 CPU 编号。
    cpu_set_t allowed;
    if (pthread_getaffinity_np(pthread_self(), sizeof(allowed), &allowed) != 0) {
        std::cerr << "could not read available CPUs\n";
        return 1;
    }
    int cpu = 0;
    while (cpu < CPU_SETSIZE && !CPU_ISSET(cpu, &allowed)) {
        ++cpu;
    }
    if (cpu == CPU_SETSIZE) {
        std::cerr << "no usable logical CPU\n";
        return 1;
    }

    // 在工作线程里读取实际掩码，确认里面只有指定的那个 CPU。
    bool pinned_as_requested = false;
    auto* pinned = util::start_thread(cpu, "check-affinity"sv, [&pinned_as_requested](int expected_cpu) {
        cpu_set_t effective;
        pinned_as_requested =
            pthread_getaffinity_np(pthread_self(), sizeof(effective), &effective) == 0 &&
            CPU_COUNT(&effective) == 1 && CPU_ISSET(expected_cpu, &effective);
    }, cpu);
    if (pinned == nullptr) {
        std::cerr << "could not start pinned worker\n";
        return 1;
    }
    pinned->join();
    delete pinned;
    if (!pinned_as_requested) {
        std::cerr << "unexpected worker affinity\n";
        return 1;
    }
    std::cout << "pinned: worker may run only on CPU " << cpu << '\n';
}
