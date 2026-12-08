#include "matching_engine.hpp"

#include <cstdlib>
#include <iostream>
#include <string_view>

using namespace matcher;

namespace {
void check(bool ok, std::string_view message) {
    if (!ok) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

void rejected(const MatchResult& result, RejectReason reason) {
    check(result.updates.empty() && result.reports.size() == 1 &&
          result.reports.front().type == ReportType::rejected &&
          result.reports.front().reason == reason, "拒单应只产生一条带原因的私有回报");
}

// 镜像跑买卖两侧。把价格较差的挂单先放入，再验证引擎仍会先吃最优价。
void lifecycle(Side maker) {
    MatchingEngine engine;
    const Side taker = maker == Side::buy ? Side::sell : Side::buy;
    const Price best = 104;
    const Price worse = maker == Side::buy ? 103 : 105;
    const Price limit = maker == Side::buy ? 102 : 106;
    const LimitOrder first{1, 1, maker, worse, 2};
    (void)engine.submit(first);                      // 市场单 1
    (void)engine.submit({1, 2, maker, best, 3});     // 市场单 2
    (void)engine.submit({2, 2, maker, best, 4});     // 市场单 3：不同客户同一单号
    (void)engine.submit({1, 3, maker, best, 5});     // 市场单 4

    rejected(engine.submit(first), RejectReason::duplicate_order);
    rejected(engine.cancel(9, 2), RejectReason::unknown_order);
    rejected(engine.submit({1, 9, maker, best, 0}), RejectReason::invalid_qty);
    rejected(engine.submit({1, 9, maker, 0, 1}), RejectReason::invalid_price);
    rejected(engine.submit({1, 9, Side::unknown, best, 1}), RejectReason::invalid_side);
    const auto cancel = engine.cancel(2, 2);
    check(cancel.reports == std::vector<ClientReport>{{ReportType::canceled, 2, 2, 3, maker, best, 0, 0, 4}} &&
          cancel.updates == std::vector<MarketUpdate>{{UpdateType::cancel, 3, maker, best, 4, 0}},
          "撤去同档中间挂单时，所属客户、订单号和撤掉的数量应正确");
    rejected(engine.cancel(2, 2), RejectReason::unknown_order);

    const auto sweep = engine.submit({3, 1, taker, limit, 9});
    const std::vector<ClientReport> reports{
        {ReportType::accepted, 3, 1, 5, taker, limit, 0, 9},
        {ReportType::filled, 3, 1, 5, taker, best, 3, 6}, {ReportType::filled, 1, 2, 2, maker, best, 3, 0},
        {ReportType::filled, 3, 1, 5, taker, best, 5, 1}, {ReportType::filled, 1, 3, 4, maker, best, 5, 0},
        {ReportType::filled, 3, 1, 5, taker, worse, 1, 0}, {ReportType::filled, 1, 1, 1, maker, worse, 1, 1}
    };
    const std::vector<MarketUpdate> updates{
        {UpdateType::trade, 0, taker, best, 3, 0}, {UpdateType::cancel, 2, maker, best, 3, 0},
        {UpdateType::trade, 0, taker, best, 5, 0}, {UpdateType::cancel, 4, maker, best, 5, 0},
        {UpdateType::trade, 0, taker, worse, 1, 0}, {UpdateType::modify, 1, maker, worse, 1, 1}
    };
    check(sweep.reports == reports && sweep.updates == updates, "跨价 FIFO 的回报或行情逐笔不符");
    rejected(engine.cancel(1, 2), RejectReason::unknown_order);
    const auto partial_cancel = engine.cancel(1, 1);
    check(partial_cancel.reports.front().canceled == 1 && partial_cancel.updates.front().qty == 1,
          "部分成交后只撤剩余量");

    // 已终结的客户单号可复用；余量挂在来单限价。越过此限价的下一单必须排队。
    (void)engine.submit(first);
    const auto rest = engine.submit({3, 2, taker, limit, 3});
    check(rest.updates == std::vector<MarketUpdate>{{UpdateType::trade, 0, taker, worse, 2, 0},
              {UpdateType::cancel, 6, maker, worse, 2, 0}, {UpdateType::add, 7, taker, limit, 1, 1}},
          "主动单的剩余量应按其原限价挂单");
    const Price outside = maker == Side::buy ? limit - 1 : limit + 1;
    const auto away = engine.submit({1, 4, maker, outside, 1});
    check(away.updates == std::vector<MarketUpdate>{{UpdateType::add, 8, maker, outside, 1, 1}},
          "未达到限价时应在己方排队");

    // 即便下一档还有量，跨过来单限价就要停止。两边随后都应能撤掉各自的挂单。
    MatchingEngine boundary;
    (void)boundary.submit(first);
    (void)boundary.submit({1, 2, maker, best, 3});
    const auto limited = boundary.submit({3, 1, taker, best, 4});
    check(limited.updates == std::vector<MarketUpdate>{{UpdateType::trade, 0, taker, best, 3, 0},
              {UpdateType::cancel, 2, maker, best, 3, 0}, {UpdateType::add, 3, taker, best, 1, 1}},
          "跨档受限时剩余量挂回己方");
    check(boundary.cancel(3, 1).reports.front().canceled == 1 &&
          boundary.cancel(1, 1).reports.front().canceled == 2, "两边余量应各自可撤");
}
}  // namespace

int main() {
    lifecycle(Side::buy);
    lifecycle(Side::sell);
}
