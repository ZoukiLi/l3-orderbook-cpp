#pragma once

#include "../../itch/itch_input.hpp"
#include "../../util/seq_lock.hpp"
#include "../../util/spsc_queue.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <utility>

namespace itch::fast {

// 一条消息处理完后的最优档。空侧数量为零；合法价格 0 仍可表示。
struct L1Snapshot {
    std::uint64_t sequence{}, bid_shares{}, ask_shares{};
    std::uint32_t bid_price{}, ask_price{};
    bool operator==(const L1Snapshot&) const = default;
};

struct LevelChange {
    char side{};
    std::uint32_t price{};
    std::uint64_t shares{};  // 更新后的整档总量。0 表示此档已经清空。
};

// 每个更新占一个环槽，读者从 sequence=1 顺序消费就能重建全深度 L2 和逐单 L3。
// 各价档用绝对总量；改价替单至多改两档。L3 保留原消息类型，含 C 的实际成交价格。
struct PublishedEvent {
    Event update{};
    std::uint64_t sequence{};
    std::array<LevelChange, 2> levels{};
    std::uint32_t price{}, remaining{};  // 本单挂价（U 为新挂价）和更新后余量。
    char side{};
    std::uint8_t level_count{};
};

template<std::size_t Capacity>
class Publisher {
    util::SpscQueue<PublishedEvent, Capacity> queue_;
    alignas(64) util::SeqLock<L1Snapshot> top_{L1Snapshot{}};
    alignas(64) std::uint64_t sequence_ = 0;

public:
    // 单写者使用，一本空簿配一个新 Publisher。满时不调用 fill、不改簿，原帧可重试。
    // fill 在本线程同步解码；它抛出时会归还预留槽。成功后同一输入不可再次提交。
    template<class BookLike, class Fill>
    [[nodiscard]] bool try_apply_with(BookLike& book, Fill&& fill) {
        return queue_.try_write_with([&](PublishedEvent& out) {
            // 队列已经预留槽位，直接填下游记录。槽内不持有原始帧或可复用订单节点的地址。
            fill(out.update);
            const Event& update = out.update;
            out.remaining = update.shares;
            if (update.kind == 'A' || update.kind == 'F') {
                book.add(update.id, update.side, update.price, update.shares);
                out.side = update.side;
                out.price = update.price;
            } else if (update.kind == 'E' || update.kind == 'C' || update.kind == 'X') {
                // 扣量时已定位挂单。C 的成交价可以不同于这里返回的挂价。
                const auto result = book.reduce(update.id, update.shares);
                out.side = result.side;
                out.price = result.price;
                out.remaining = result.remaining;
            } else {
                // 整单删除和替单需要先取旧单的方向和挂价。
                const auto old = [&] {
                    if constexpr (requires { book.find_ptr(update.id); }) return book.find_ptr(update.id);
                    else return book.find(update.id);
                }();
                if (!old) throw std::runtime_error("market update references unknown order");
                out.side = old->side;
                out.price = old->price;
                switch (update.kind) {
                case 'D':
                    book.erase(update.id);
                    out.remaining = 0;
                    break;
                case 'U':
                    book.replace(update.id, update.new_id, update.price, update.shares);
                    if (out.price != update.price)
                        out.levels[out.level_count++] = {out.side, out.price, book.quantity(out.side, out.price)};
                    out.price = update.price;
                    break;
                default:
                    throw std::runtime_error("unsupported order book event");
                }
            }
            out.levels[out.level_count++] = {out.side, out.price, book.quantity(out.side, out.price)};

            // 先提交同一序号的快照，随后回调退出、SPSC 发布写索引。两条通道允许读者进度不同。
            out.sequence = ++sequence_;
            const auto [bid, ask] = book.best();
            top_.publish({out.sequence, bid ? bid->shares : 0, ask ? ask->shares : 0,
                          bid ? bid->price : 0, ask ? ask->price : 0});
        });
    }

    // 已经解码的调用方可以交一条标量记录；原始行情入口用上面的回调直接解入环槽。
    template<class BookLike>
    [[nodiscard]] bool try_apply(BookLike& book, const Event& update) {
        return try_apply_with(book, [&](Event& slot) { slot = update; });
    }

    // 单一事件读者只在回调期间借用此槽，正常返回才消费；抛出会保留它以供重读。
    // 有外部副作用的消费者需要按序号去重。快照可有多个读者。
    template<class Read>
    [[nodiscard]] bool try_read(Read&& read) {
        return queue_.try_read_with([&](const PublishedEvent& out) { read(out); });
    }

    [[nodiscard]] std::optional<L1Snapshot> latest() const noexcept { return top_.try_read(); }
};

} // namespace itch::fast
