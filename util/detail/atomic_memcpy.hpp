#pragma once

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <type_traits>

namespace util::detail {

static_assert(std::atomic<std::uint64_t>::is_always_lock_free);

template <class T>
inline constexpr std::size_t atomic_word_count =
    (sizeof(T) + sizeof(std::uint64_t) - 1) / sizeof(std::uint64_t);

// 共享槽由自然对齐的原子字组成，最后一个字可以只用一部分。
// 调用方使用无填充的定长记录，跨版本混合的字也须构成合法的 T。
template <class T>
    requires (std::is_trivially_copyable_v<T> && std::is_trivially_copy_assignable_v<T> &&
              std::has_unique_object_representations_v<T>)
using AtomicWords = std::array<std::atomic<std::uint64_t>, atomic_word_count<T>>;

template <class T>
void copy_to_atomic(AtomicWords<T>& dst, const T& src) noexcept {
    const auto* bytes = reinterpret_cast<const std::byte*>(std::addressof(src));
    // 先发布外层的覆盖标记，再逐字写共享槽。普通源对象可以不按 8 字节对齐。
    std::atomic_thread_fence(std::memory_order_release);
    for (std::size_t i = 0; i < sizeof(T) / sizeof(std::uint64_t); ++i) {
        std::uint64_t word;
        std::memcpy(&word, bytes, sizeof(word));
        dst[i].store(word, std::memory_order_relaxed);
        bytes += sizeof(word);
    }
    constexpr auto tail = sizeof(T) % sizeof(std::uint64_t);
    if constexpr (tail != 0) {
        std::uint64_t word{};
        std::memcpy(&word, bytes, tail);
        dst.back().store(word, std::memory_order_relaxed);
    }
}

template <class T>
void copy_from_atomic(const AtomicWords<T>& src, T& dst) noexcept {
    // dst 是读者自己的活对象，只写属于它的字节。
    auto* bytes = reinterpret_cast<std::byte*>(std::addressof(dst));
    for (std::size_t i = 0; i < sizeof(T) / sizeof(std::uint64_t); ++i) {
        const auto word = src[i].load(std::memory_order_relaxed);
        std::memcpy(bytes, &word, sizeof(word));
        bytes += sizeof(word);
    }
    constexpr auto tail = sizeof(T) % sizeof(std::uint64_t);
    if constexpr (tail != 0) {
        const auto word = src.back().load(std::memory_order_relaxed);
        std::memcpy(bytes, &word, tail);
    }
    // 若读到了正在覆盖的新字，外层随后复查版本或覆盖位置就能发现。
    std::atomic_thread_fence(std::memory_order_acquire);
}

template <class T>
[[nodiscard]] T copy_from_atomic(const AtomicWords<T>& src) noexcept {
    // 按值读取时用等长的字节数组接收结果，因此也支持没有默认构造函数的记录。
    std::array<std::byte, sizeof(T)> bytes;
    copy_from_atomic(src, bytes);
    return std::bit_cast<T>(bytes);
}

}  // namespace util::detail
