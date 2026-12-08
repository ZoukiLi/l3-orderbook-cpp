#pragma once

#include "book_output.hpp"

namespace itch::fast {

enum class FeedResult { ignored, published, full };

// 一次调用借用一条 ITCH 消息体（不含两字节长度）。同一标的由同一写者按源顺序调用。
// 满时尚未改簿；保留原帧，等消费者腾出空间后重试。成功返回时两条输出均已发布。
template<bool Simd = false, bool Hints = false, class BookLike, std::size_t Capacity>
FeedResult on_frame(Bytes frame, std::uint16_t locate, BookLike& book, Publisher<Capacity>& downstream) {
    if (!is_book_frame<Hints>(frame, locate)) return FeedResult::ignored;
    const bool ok = downstream.try_apply_with(book, [&](Event& slot) {
        decode_into<Simd, Hints>(frame, slot);
    });
    return ok ? FeedResult::published : FeedResult::full;
}

} // namespace itch::fast
