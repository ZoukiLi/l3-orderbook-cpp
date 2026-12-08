#pragma once

#include "util/spsc_queue.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <ostream>
#include <string_view>
#include <thread>

namespace util {

enum class LogLevel { info, warning, error };
enum class LogResult { queued, full, too_long, closed };

// 一个生产者提交日志并关闭。输出流要活到 close() 返回，其间由后台线程使用。
template <std::size_t Capacity = 1024>
class AsyncLogger {
    using Clock = std::chrono::steady_clock;

public:
    static constexpr std::size_t max_message_size = 120;

    explicit AsyncLogger(std::ostream& sink)
        : sink_(sink), worker_([this] { consume(); }) {}

    ~AsyncLogger() {
        (void)close();
    }

    // 记录拥有消息副本。队列满时调用方可以选择丢弃或在合适的位置重试。
    [[nodiscard]] LogResult try_log(LogLevel level, std::string_view message) noexcept {
        if (closing_.load(std::memory_order_relaxed)) {
            return LogResult::closed;
        }
        if (message.size() > max_message_size) {
            return LogResult::too_long;
        }
        if (!queue_.try_emplace(level, message, started_)) {
            return LogResult::full;
        }
        wake_worker();
        return LogResult::queued;
    }

    // 停止接收，等后台排空并 flush。返回流的写入结果。
    bool close() {
        if (worker_.joinable()) {
            closing_.store(true, std::memory_order_release);
            wake_worker();
            worker_.join();
        }
        return write_ok_;
    }

private:
    struct Record {
        Clock::duration elapsed;
        LogLevel level;
        std::size_t size;
        std::array<char, max_message_size> text{};

        Record(LogLevel level, std::string_view message, Clock::time_point start) noexcept
            : elapsed(Clock::now() - start), level(level), size(message.size()) {
            if (size != 0) {
                std::memcpy(text.data(), message.data(), size);
            }
        }
    };

    void wake_worker() noexcept {
        pending_.store(true, std::memory_order_release);
        pending_.notify_one();
    }

    void consume() noexcept {
        try {
            for (;;) {
                // 先清通知再排空。排空期间的新通知会留给下一轮。
                pending_.wait(false, std::memory_order_relaxed);
                pending_.exchange(false, std::memory_order_acquire);
                const bool closing = closing_.load(std::memory_order_acquire);
                while (auto record = queue_.try_pop()) {
                    write(*record);
                }
                // 先看到关闭再排空，保证最后一批已发布的日志也被处理。
                if (closing) {
                    break;
                }
            }
            sink_.flush();
            write_ok_ = static_cast<bool>(sink_);
        } catch (...) {
            write_ok_ = false;
        }
    }

    void write(const Record& record) {
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(record.elapsed);
        sink_ << "[+" << us.count() << " us] [" << level_name(record.level) << "] ";
        for (std::size_t i = 0; i < record.size; ++i) {
            switch (record.text[i]) {
            case '\n': sink_ << "\\n"; break;
            case '\r': sink_ << "\\r"; break;
            case '\\': sink_ << "\\\\"; break;
            default: sink_.put(record.text[i]); break;
            }
        }
        sink_.put('\n');
    }

    static const char* level_name(LogLevel level) noexcept {
        switch (level) {
        case LogLevel::info: return "INFO";
        case LogLevel::warning: return "WARN";
        case LogLevel::error: return "ERROR";
        }
        return "UNKNOWN";
    }

    std::ostream& sink_;
    const Clock::time_point started_ = Clock::now();
    SpscQueue<Record, Capacity> queue_;
    std::atomic<bool> pending_{false};
    std::atomic<bool> closing_{false};
    bool write_ok_ = true;  // 后台线程写，调用方在 join() 后读。
    std::thread worker_;  // 最后创建，确保它用到的成员已经构造好。
};

}  // namespace util
