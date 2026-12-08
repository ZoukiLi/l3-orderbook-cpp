#include "util/seq_lock.hpp"
#include <cstring>

struct Quote {
    std::uint64_t bid;
    std::uint64_t ask;
};
static_assert(sizeof(Quote) == 16);

// src、dst 指向不同的报价；读出和写入用同一段 16 字节复制。
extern "C" void copy_quote(Quote& dst, const Quote& src) {
    std::memcpy(&dst, &src, sizeof(Quote));
}

extern "C" void atomic_store(util::detail::AtomicWords<Quote>& record, const Quote& src) {
    util::detail::copy_to_atomic(record, src);
}

extern "C" void atomic_load(Quote& dst, const util::detail::AtomicWords<Quote>& record) {
    dst = util::detail::copy_from_atomic<Quote>(record);
}

extern "C" bool atomic_try_read(const util::SeqLock<Quote>& snapshot, Quote& out) {
    const auto value = snapshot.try_read();
    if (!value) return false;
    out = *value;
    return true;
}

// 仅观察汇编。按项目的相同版本校验顺序，把共享载荷换成普通 Quote。
struct RawSnapshot {
    std::atomic<std::uint64_t> version{0};
    Quote data{};
};

extern "C" bool raw_try_read(const RawSnapshot& snapshot, Quote& out) {
    const auto before = snapshot.version.load(std::memory_order_acquire);
    if (before % 2 != 0) return false;
    Quote copy;
    std::memcpy(&copy, &snapshot.data, sizeof(copy));
    if (snapshot.version.load(std::memory_order_relaxed) != before) return false;
    out = copy;
    return true;
}

extern "C" void raw_publish(RawSnapshot& snapshot, const Quote& value) {
    const auto old = snapshot.version.load(std::memory_order_relaxed);
    snapshot.version.store(old + 1, std::memory_order_relaxed);
    std::memcpy(&snapshot.data, &value, sizeof(value));
    snapshot.version.store(old + 2, std::memory_order_release);
}
