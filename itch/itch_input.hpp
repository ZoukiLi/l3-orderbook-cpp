#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>

#if (defined(__GNUC__) || defined(__clang__)) && defined(__x86_64__)
#include <tmmintrin.h>
#define ITCH_X86_SHUFFLE 1
#endif

namespace itch::fast {

using Bytes = std::span<const std::byte>;

// 这些是从 ITCH 取出的标量。消息体一直留在调用方的缓冲区，回调在当前线程完成。
struct Event {
    char kind{}, side{};
    std::uint64_t id{}, new_id{};
    std::uint32_t price{}, shares{};
    std::uint64_t match_id{};
    char printable{};
    bool operator==(const Event&) const = default;
};

namespace input_detail {

template<class UInt>
inline UInt be(const std::byte* p) noexcept {
    // memcpy 一个固定宽度的整数允许地址不对齐；优化构建通常生成一次 load 及字节序转换。
    UInt value;
    std::memcpy(&value, p, sizeof(value));
    if constexpr (std::endian::native == std::endian::little) {
#if defined(__GNUC__) || defined(__clang__)
        if constexpr (sizeof(UInt) == 2) return __builtin_bswap16(value);
        if constexpr (sizeof(UInt) == 4) return __builtin_bswap32(value);
        if constexpr (sizeof(UInt) == 8) return __builtin_bswap64(value);
#else
        if constexpr (sizeof(UInt) == 2) return static_cast<UInt>((value << 8) | (value >> 8));
        if constexpr (sizeof(UInt) == 4) {
            return ((value & 0xffu) << 24) | ((value & 0xff00u) << 8) |
                   ((value >> 8) & 0xff00u) | (value >> 24);
        }
        if constexpr (sizeof(UInt) == 8) {
            const auto high = be<std::uint32_t>(p);
            const auto low = be<std::uint32_t>(p + 4);
            return (static_cast<UInt>(high) << 32) | low;
        }
#endif
    }
    return value;
}

inline void need(Bytes message, std::size_t size) {
    if (message.size() < size) throw std::runtime_error("truncated ITCH message");
}

struct Pair {
    std::uint64_t id, other;
};

#ifdef ITCH_X86_SHUFFLE
// 一次不对齐载入，pshufb 同时完成两字段的大端转换；每个分支保证 16 字节都在本帧内。
template<char Kind>
__attribute__((target("ssse3"))) inline Pair shuffle(const std::byte* p) {
    constexpr bool short_frame = Kind == 'X';
    const auto raw = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + (short_frame ? 7 : 11)));
    __m128i mask;
    if constexpr (Kind == 'U')
        mask = _mm_setr_epi8(7,6,5,4,3,2,1,0,15,14,13,12,11,10,9,8);
    else if constexpr (Kind == 'A')
        mask = _mm_setr_epi8(7,6,5,4,3,2,1,0,12,11,10,9,-1,-1,-1,-1);
    else if constexpr (short_frame)
        mask = _mm_setr_epi8(11,10,9,8,7,6,5,4,15,14,13,12,-1,-1,-1,-1);
    else
        mask = _mm_setr_epi8(7,6,5,4,3,2,1,0,11,10,9,8,-1,-1,-1,-1);
    const auto result = _mm_shuffle_epi8(raw, mask);
    return {static_cast<std::uint64_t>(_mm_cvtsi128_si64(result)),
            static_cast<std::uint64_t>(_mm_cvtsi128_si64(_mm_srli_si128(result, 8)))};
}
#endif

template<bool Simd, char Kind>
inline Pair fields(const std::byte* p) {
#ifdef ITCH_X86_SHUFFLE
    if constexpr (Simd) return shuffle<Kind>(p);
#endif
    const auto id = be<std::uint64_t>(p + 11);
    if constexpr (Kind == 'U') return {id, be<std::uint64_t>(p + 19)};
    return {id, be<std::uint32_t>(p + (Kind == 'A' ? 20 : 19))};
}

} // namespace input_detail

inline bool has_simd() noexcept {
#ifdef ITCH_X86_SHUFFLE
    return __builtin_cpu_supports("ssse3");
#else
    return false;
#endif
}

// 输入是一段完整的 BinaryFILE 数据，长度前缀只用于划出消息边界。
class FrameCursor {
public:
    explicit FrameCursor(Bytes file) : rest_(file) {}
    Bytes next() {
        if (rest_.empty()) return {};
        input_detail::need(rest_, 2);
        const auto size = input_detail::be<std::uint16_t>(rest_.data());
        if (size < 11 || size > rest_.size() - 2) throw std::runtime_error("invalid ITCH frame length");
        const auto frame = rest_.subspan(2, size);
        rest_ = rest_.subspan(2 + size);
        return frame;
    }
private:
    Bytes rest_;
};

template<class Fn>
void walk_frames(Bytes file, Fn&& fn) {
    FrameCursor cursor(file);
    for (auto frame = cursor.next(); !frame.empty(); frame = cursor.next()) fn(frame);
}

inline char message_type(Bytes frame) {
    input_detail::need(frame, 1);
    return static_cast<char>(frame[0]);
}

inline std::uint16_t stock_locate(Bytes frame) {
    input_detail::need(frame, 3);
    return input_detail::be<std::uint16_t>(frame.data() + 1);
}

// 调用方已确认这是 R 消息。交易所用空格填满八字节的股票代码。
inline std::string_view directory_symbol(Bytes frame) {
    input_detail::need(frame, 39);
    std::string_view name(reinterpret_cast<const char*>(frame.data() + 11), 8);
    while (name.ends_with(' ')) name.remove_suffix(1);
    return name;
}

inline std::optional<std::uint16_t> find_locate(Bytes file, std::string_view symbol) {
    FrameCursor cursor(file);
    for (auto m = cursor.next(); !m.empty(); m = cursor.next()) {
        if (message_type(m) != 'R') continue;
        if (directory_symbol(m) == symbol) return stock_locate(m);
    }
    return std::nullopt;
}

inline bool is_book_type(char kind) noexcept {
    switch (kind) {
    case 'A': case 'F': case 'E': case 'C': case 'X': case 'D': case 'U': return true;
    default: return false;
    }
}

// 原始窗口可以跨股票；单标的基准专门验证「丢弃为冷路径」的预测是否真有收益。
template<bool Hints = false>
bool is_book_frame(Bytes frame, std::uint16_t target) {
    using namespace input_detail;
    need(frame, 11);
    const bool discard = stock_locate(frame) != target;
    if constexpr (Hints) {
        if (discard) [[unlikely]] return false;
    } else if (discard) return false;

    return is_book_type(message_type(frame));
}

// 先按股票和类型筛选，再直接填调用方提供的槽位，读入的报价、ID 均为主机字节序。
template<bool Simd = false, bool Hints = false>
void decode_into(Bytes frame, Event& e) {
    using namespace input_detail;
    need(frame, 11);
    const auto* p = frame.data();
    e = {};
    e.kind = static_cast<char>(p[0]);
    auto add = [&] {
        need(frame, e.kind == 'A' ? 36 : 40);
        const auto [id, qty] = fields<Simd,'A'>(p);
        e.id = id;
        e.side = static_cast<char>(p[19]);
        e.price = be<std::uint32_t>(p + 32);
        e.shares = static_cast<std::uint32_t>(qty);
    };
    // 两版的判断相同，提示版把 A 预测为热分支；无需为每条消息切换模式。
    if constexpr (Hints) {
        if (e.kind == 'A') [[likely]] { add(); return; }
    } else if (e.kind == 'A') { add(); return; }
    switch (e.kind) {
    case 'F': add(); break;
    case 'E': case 'C': {
        need(frame, e.kind == 'E' ? 31 : 36);
        const auto [id, qty] = fields<Simd,'E'>(p);
        e.id = id;
        e.shares = static_cast<std::uint32_t>(qty);
        e.match_id = be<std::uint64_t>(p + 23);
        if (e.kind == 'C') {
            e.printable = static_cast<char>(p[31]);
            e.price = be<std::uint32_t>(p + 32);
        }
        break;
    }
    case 'X': {
        need(frame, 23);
        const auto [id, qty] = fields<Simd,'X'>(p);
        e.id = id;
        e.shares = static_cast<std::uint32_t>(qty);
        break;
    }
    case 'D':
        need(frame, 19);
        e.id = be<std::uint64_t>(p + 11);
        break;
    case 'U': {
        need(frame, 35);
        const auto [old_id, new_id] = fields<Simd,'U'>(p);
        e.id = old_id;
        e.new_id = new_id;
        e.shares = be<std::uint32_t>(p + 27);
        e.price = be<std::uint32_t>(p + 31);
        break;
    }
    default: throw std::invalid_argument("decode_into expects a book event");
    }
}

// 便利接口供单线程回放、预扫描、对照测试使用。Simd=true 前由调用方检查 has_simd()。
template<bool Simd = false, bool Hints = false, class Fn>
bool decode(Bytes frame, std::uint16_t target, Fn&& fn) {
    if (!is_book_frame<Hints>(frame, target)) return false;
    Event e;
    decode_into<Simd,Hints>(frame, e);
    fn(e);
    return true;
}

} // namespace itch::fast

#undef ITCH_X86_SHUFFLE
