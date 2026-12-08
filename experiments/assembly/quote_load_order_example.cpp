#include <atomic>
#include <cstdint>
#include <cstring>

struct Quote {
    std::uint64_t bid;
    std::uint64_t ask;
};
static_assert(sizeof(Quote) == 16);

// 普通条件对照。src 在本次调用期间稳定。
extern "C" void copy_if_needed(const Quote& src, Quote& out, bool keep) {
    Quote copy;
    std::memcpy(&copy, &src, sizeof(copy));
    if (keep) out = copy;
}

struct Snapshot {
    std::atomic<std::uint64_t> version;
    Quote data;
};

// 只检查生成的指令，不运行有数据竞争的线程。
template <std::memory_order CheckOrder>
bool read_once(const Snapshot& src, Quote& out) {
    const auto before = src.version.load(std::memory_order_acquire);
    if (before % 2 != 0) return false;
    Quote copy;
    std::memcpy(&copy, &src.data, sizeof(copy));
    if (src.version.load(CheckOrder) != before) return false;
    out = copy;
    return true;
}

extern "C" bool check_relaxed(const Snapshot& src, Quote& out) {
    return read_once<std::memory_order_relaxed>(src, out);
}
extern "C" bool check_acquire(const Snapshot& src, Quote& out) {
    return read_once<std::memory_order_acquire>(src, out);
}
