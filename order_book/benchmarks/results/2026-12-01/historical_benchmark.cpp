// 同一行情、相同解码和买卖一档查询；簿版本只在进入回放前选择一次。
#include "../../../market_books/v1/market_books.hpp"
#include "../../../single_book/v1/order_book.hpp"
#include "../../../single_book/v2/order_book.hpp"
#include "../../../../itch/mapped_file.hpp"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <iomanip>
#include <iostream>

namespace {
using Clock = std::chrono::steady_clock;
using itch::fast::Bytes;

struct Run {
    std::size_t frames{}, updates{}, books{};
    std::uint64_t checksum{};
    double seconds{};
};

std::uint64_t quote(const std::optional<itch::Level>& level) {
    return level ? (std::uint64_t{level->price} * 2654435761u ^ level->shares) : 0;
}

template<class Book, bool Sample = false>
Run replay(Bytes file, const std::vector<std::string>& symbols,
           std::vector<std::int64_t>& samples) {
    itch::market::v1::MarketBooks<Book> market(symbols);
    Run r;
    const auto start = Clock::now();
    itch::fast::walk_frames(file, [&](Bytes frame) {
        ++r.frames;
        const auto locate = market.select(frame);
        if (!locate) return;
        // 单笔口径从过滤命中到 BBO 就绪。另一次回放才逐笔打点。
        Clock::time_point before;
        if constexpr (Sample) before = Clock::now();
        const auto bbo = market.apply_frame(*locate, frame).best();
        if constexpr (Sample) {
            const auto elapsed = Clock::now() - before;
            samples.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
        }
        r.checksum = r.checksum * 31 + quote(bbo.bid) + 7 * quote(bbo.ask);
        ++r.updates;
    });
    r.seconds = std::chrono::duration<double>(Clock::now() - start).count();
    market.check_subscription();
    r.books = market.book_count();
    return r;
}

template<class Book>
void measure(Bytes file, const std::vector<std::string>& symbols, unsigned runs) {
    std::vector<std::int64_t> samples;
    const auto warm = replay<Book>(file, symbols, samples);
    const auto check = [&](const Run& r) {
        if (r.checksum != warm.checksum || r.updates != warm.updates || r.books != warm.books)
            throw std::runtime_error("replays disagree");
    };
    std::vector<double> times;
    for (unsigned i = 0; i < runs; ++i) {
        const auto run = replay<Book>(file, symbols, samples);
        check(run);
        times.push_back(run.seconds);
    }
    std::sort(times.begin(), times.end());
    const double seconds = (times[(runs - 1) / 2] + times[runs / 2]) / 2;
    std::cout << std::fixed << std::setprecision(3)
              << " frames=" << warm.frames << " updates=" << warm.updates << " books=" << warm.books
              << " runs=" << runs << " median_seconds=" << seconds
              << " frames/s=" << warm.frames / seconds << " updates/s=" << warm.updates / seconds
              << " checksum=" << warm.checksum;
    if (symbols.size() == 1 && warm.updates != 0) {
        samples.reserve(warm.updates);
        check(replay<Book, true>(file, symbols, samples));
        std::sort(samples.begin(), samples.end());
        const auto percentile = [&](unsigned p) { return samples[(samples.size() * p + 99) / 100 - 1]; };
        std::cout << " p50_ns=" << percentile(50) << " p99_ns=" << percentile(99);
    }
    std::cout << '\n';
}
} // namespace

int main(int argc, char** argv) try {
    if (argc < 2) throw std::invalid_argument(
        "usage: historical_benchmark FILE [--all | --symbol SYMBOL ...] [--book v1|v2] [--runs N]");
    std::string_view version = "v2";
    std::vector<std::string> symbols;
    unsigned runs = 3;
    bool all = false;
    for (int i = 2; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--all") all = true;
        else if (arg == "--symbol" && i + 1 < argc) symbols.emplace_back(argv[++i]);
        else if (arg == "--book" && i + 1 < argc) version = argv[++i];
        else if (arg == "--runs" && i + 1 < argc) {
            const std::string_view n = argv[++i];
            const auto [end, ec] = std::from_chars(n.data(), n.data() + n.size(), runs);
            if (ec != std::errc{} || end != n.data() + n.size() || runs == 0)
                throw std::invalid_argument("expected positive --runs");
        } else throw std::invalid_argument("invalid benchmark option: " + std::string(arg));
    }
    if (all && !symbols.empty()) throw std::invalid_argument("choose --all or --symbol");
    const itch::fast::MappedFile file(argv[1]);
    std::cout << "book=" << version << " scope=";
    if (symbols.empty()) std::cout << "all";
    for (std::size_t i = 0; i < symbols.size(); ++i) std::cout << (i ? "," : "") << symbols[i];
    if (version == "v1") measure<itch::book::v1::OrderBook>(file.bytes(), symbols, runs);
    else if (version == "v2") measure<itch::book::v2::OrderBook>(file.bytes(), symbols, runs);
    else throw std::invalid_argument("expected --book v1 or v2");
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
