#include "book_feed.hpp"
#include "fast_book.hpp"
#include "../../itch/mapped_file.hpp"

#include <iostream>

// 教学参数对应项目自带来源说明的 AAPL 历史片段，整数价格以万分之一美元为单位。
int main(int argc, char** argv) {
    using namespace itch::fast;
    try {
        if (argc != 2) throw std::invalid_argument("usage: itch_downstream_demo AAPL.itch");
        const MappedFile file(argv[1]);
        const auto data = file.bytes();
        const auto locate = find_locate(data, "AAPL").value();
        Book book(128, 900000, 1900000, 100);
        Publisher<1> output;

        // 消费者只读输出。故意只留一个槽，以便直观看到满时如何重试同一帧。
        std::size_t frame_no{}, queued_frame{}, consumed{}, full{};
        auto consume = [&](const PublishedEvent& p) {
            if (p.sequence != ++consumed) throw std::runtime_error("event sequence gap");
            if (p.update.id != 42165) return;
            const auto top = output.latest().value();
            if (top.sequence != p.sequence) throw std::runtime_error("demo snapshot out of step");
            const auto& level = p.levels[p.level_count - 1];
            std::cout << "frame=" << queued_frame << " seq=" << p.sequence << ' ' << p.update.kind
                      << "  L1 bid=" << top.bid_price << 'x' << top.bid_shares
                      << " ask=" << top.ask_price << 'x' << top.ask_shares
                      << "  L2 " << level.side << '@' << level.price << '=' << level.shares
                      << "  L3 id=" << p.update.id << " remaining=" << p.remaining << '\n';
        };
        walk_frames(data, [&](Bytes body) {
            ++frame_no;
            auto status = on_frame(body, locate, book, output);
            if (status == FeedResult::ignored) return;
            if (status == FeedResult::full) {
                ++full;
                if (!output.try_read(consume)) throw std::runtime_error("expected an outstanding event");
                status = on_frame(body, locate, book, output);
                if (status != FeedResult::published) throw std::runtime_error("retry failed");
            }
            queued_frame = frame_no;
        });
        (void)output.try_read(consume);
        if (output.latest()->sequence != consumed) throw std::runtime_error("missing final event");
        std::cout << "consumed=" << consumed << " sequence_gaps=0 full_retries=" << full << '\n';
    } catch (const std::exception& ex) {
        std::cerr << ex.what() << '\n';
        return 1;
    }
}
