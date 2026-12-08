#include "util/async_logger.hpp"

#include <iostream>
#include <latch>
#include <sstream>
#include <string>
#include <thread>

namespace {

using util::LogLevel;
using util::LogResult;

bool show_demo() {
    // 用内存流便于验证输出；真实调用也可以传 std::ofstream。
    std::ostringstream output;
    util::AsyncLogger<8> logger(output);
    std::string message = "order 101 accepted";
    if (logger.try_log(LogLevel::info, message) != LogResult::queued) {
        return false;
    }
    message = "producer reused its string";
    if (logger.try_log(LogLevel::warning, "feed gap\nretry scheduled") != LogResult::queued
        || logger.try_log(LogLevel::error, "order 102 rejected") != LogResult::queued) {
        return false;
    }

    // 关闭后才读取流，正常关闭会排空最后一批日志。
    const std::string oversized(util::AsyncLogger<8>::max_message_size + 1, 'x');
    if (logger.try_log(LogLevel::info, oversized) != LogResult::too_long
        || !logger.close() || !logger.close()
        || logger.try_log(LogLevel::info, "after close") != LogResult::closed) {
        return false;
    }
    const auto logs = output.str();
    const auto info = logs.find("[INFO] order 101 accepted");
    const auto warning = logs.find("[WARN] feed gap\\nretry scheduled");
    const auto error = logs.find("[ERROR] order 102 rejected");
    const bool in_order = info < warning && warning < error && error != std::string::npos;
    std::cout << logs;
    return in_order;
}

bool burst_check() {
    std::ostringstream output;
    util::AsyncLogger<2> logger(output);
    constexpr int count = 5'000;
    for (int i = 0; i < count; ++i) {
        const auto message = std::to_string(i);
        // 测试主动重试，业务线程可以按自己的策略处理 full。
        while (logger.try_log(LogLevel::info, message) == LogResult::full) {
            std::this_thread::yield();
        }
    }
    if (!logger.close()) {
        return false;
    }
    std::istringstream input(output.str());
    std::string line;
    for (int i = 0; i < count; ++i) {
        if (!std::getline(input, line) || !line.ends_with(" [INFO] " + std::to_string(i))) {
            return false;
        }
    }
    return !std::getline(input, line);
}

class PausedSink : public std::streambuf {
public:
    std::latch entered{1};
    std::latch resume{1};

private:
    int_type overflow(int_type ch) override {
        if (first_) {
            first_ = false;
            entered.count_down();
            resume.wait();
        }
        return traits_type::not_eof(ch);
    }

    bool first_ = true;
};

bool full_check() {
    // 暂停后台输出时，第一条在写，第二条占满队列，第三条应立即报告 full。
    PausedSink buffer;
    std::ostream output(&buffer);
    util::AsyncLogger<1> logger(output);
    if (logger.try_log(LogLevel::info, "writing") != LogResult::queued) {
        return false;
    }
    buffer.entered.wait();
    const auto second = logger.try_log(LogLevel::info, "queued");
    const auto third = logger.try_log(LogLevel::info, "full");
    buffer.resume.count_down();
    return logger.close() && second == LogResult::queued && third == LogResult::full;
}

class FailedFlush : public std::stringbuf {
    int sync() override { return -1; }
};

bool sink_failure_check() {
    // 用失败的 flush 模拟日志写出故障，验证 close() 能将它报告给调用方。
    FailedFlush buffer;
    std::ostream output(&buffer);
    output.exceptions(std::ios::badbit);
    util::AsyncLogger<2> logger(output);
    return logger.try_log(LogLevel::info, "pending") == LogResult::queued && !logger.close();
}

}  // namespace

int main() {
    if (!show_demo() || !full_check() || !burst_check() || !sink_failure_check()) {
        std::cerr << "logger verification failed\n";
        return 1;
    }
    std::cerr << "Logger verified: FIFO, full queue, message ownership, drain on close and sink failure\n";
}
