# 共同 parser 下的单线程 L3 订单簿实验

本文的 v3 是价档指针窗口与通用 PMR 的历史实现。当前源码和同场前后对比见[定长订单槽与内嵌价档复测](fixed-slots/README.md)。

本次用同一份 2019-12-30 Nasdaq BX 全日文件，通过上游同一个 `itch::Parser`、相同的 visitor、按 locate 惰性建簿的数组和相同的计时器，替换其中的单票簿。撮合、网络和异步发布均在测量边界以外。行情共 29,156,757 帧、26,748,132 次改簿，涉及 7,380 只股票。

## 第一阶段 · 全市场每笔改簿后取 BBO

同为 1,024 档时的后续归因实验见[价档、订单池与订单号索引的独立替换](price-layout/README.md)，附对应源码补丁和逐轮读数。

| 实现 | 每侧窗口 | 五轮中位秒 | 五轮最短–最长秒 | 百万更新/秒 | 峰值 RSS 中位 MiB | 窗口定位含初建 |
|---|---:|---:|---:|---:|---:|---:|
| v2 | — | 6.084 | 5.20–6.30 | 4.40 | 841 | — |
| itch5 | 1,024 | 6.263 | 5.16–7.65 | 4.27 | 1174 | 23,457 |
| v3 双链 | 64 | 7.697 | 6.70–8.08 | 3.48 | 855 | 167,768 |
| v3 双链 | 256 | 8.636 | 7.16–9.91 | 3.10 | 876 | 46,774 |
| v3 双链 | 1,024 | 8.407 | 7.74–8.91 | 3.18 | 958 | 23,457 |
| v3 双链 | 4,096 | 9.712 | 9.10–10.19 | 2.75 | 1288 | 16,817 |

本轮选择 **64 档**进入 FIFO 对照。64 档相对 1,024 档五个同轮比较均领先，相对 256 档有四轮领先。4,096 档减少重定位，但在本次布局中耗时和内存都更高。v2 中位数领先全部 v3 窗口，上游与 v2 各有同轮胜出；窗口覆盖率和搜索的渐进复杂度都不能直接决定本机速度。

## 第二阶段 · 固定 64 档

| FIFO | 五轮中位秒 | 五轮最短–最长秒 | 百万更新/秒 | 峰值 RSS 中位 MiB |
|---|---:|---:|---:|---:|
| linked | 8.703 | 6.80–13.89 | 3.07 | 855 |
| small4 | 9.484 | 7.72–11.93 | 2.82 | 856 |
| deque | 11.775 | 11.30–14.71 | 2.27 | 894 |
| links | 9.576 | 7.81–10.01 | 2.79 | 857 |

同轮比较，侵入式双链对 small4 为 4/5 轮领先，对 deque 为 5/5，对独立链接表为 3/5。中间有一轮双链耗时 13.89 秒，报告保留了这次读数。短队列在历史数据中占比高，但内嵌四槽的实现也要找被删元素并维护连续存储；这次它并未改善全日中位数。独立链接表与节点内双链的差异还包括 32 位槽号与空闲槽回收，无法单归因于指针宽度。

## 改簿、单票延迟、解析器

| 版本 | 全市场解析＋仅改簿，中位秒 | AAPL 命中到本地 BBO，P50 / P99 / P99.9（ns） |
|---|---:|---:|
| itch5 | 4.278 | 84 / 545 / 3342 |
| v2 | 6.849 | 70 / 380 / 1975 |
| linked | 6.629 | 66 / 528 / 2045 |
| small4 | 8.910 | 118 / 1913 / 10245 |
| deque | 11.050 | 138 / 1812 / 12027 |
| links | 7.004 | 109 / 1263 / 5257 |

这些列各跑三遍，分位数取各遍分位数的中位数。上游在仅改簿口径最快。AAPL 上 v2 的 P99 最低；与全市场吞吐的热路径不同。各模式在不同轮次采集，不能把两个中位耗时直接相减当作每次读 BBO 的成本。

解析同一组字段并消费校验和，上游中位 0.390 秒（74.8 百万帧/秒），本地 decoder 为 0.719 秒（40.6 百万帧/秒）。该独立解析阶段包含校验和计算。两者相同的字段摘要和每次原始耗时都在 CSV 的 decode 行；native-parser 行的 RSS 未采集。

## 正确性证据

v1 参考簿、原版 itch5、v2、四种宽度的 linked、以及三种 v3.1 队列，在每笔改簿后对 BBO、活单数和受影响订单的剩余量计算相同滚动摘要 `76043528577045502`。每 600 万次更新以及结束时，按 locate、方向、价档、FIFO 遍历，核对订单计数、索引及档内总量；五个检查点的深度摘要均为 `93666731741111123`。收盘均为零活单。性能场次全市场逐笔 BBO 的摘要为 `450187516010198325`。源程序和十次校验行都保留。另用[逐笔直接对照测试](../../../tests/v3_fifo.cpp)覆盖四种宽度与四种队列的价档边界、深档墓碑压紧、同价替单、清档和槽复用。

Clang 优化构建的查单、生命周期、v3 FIFO 回归全部通过。GCC 14 的 ASan＋UBSan 另外通过四种队列和四个窗口的直接差分、同价替单触发压紧，以及通过正式市场层更新两只股票的测试。

## perf 实际定位到了哪里

7 组整进程计数与用户态采样均已保留。v2 的价档树 `try_emplace` 占 Self 的 19.09%。v3 双链的 `best()` 在 64 档占 20.02%，4,096 档占 22.58%。订单簿变化后，值得单独验证的路径转到了每次都查询两侧 BBO 的成本。WSL 的 cycles、instructions、cache-misses 计数器均未提供，当前证据无法度量 CPU cache 未命中数。具体如何从 stat 走到 report、annotate 以及如何在真机验证，见 [perf 实测流程](PERF.md)。

## 实现和复跑

- [上游基线](https://github.com/danielsezhang/itch5-orderbook/tree/c3d4592918c4ffb078d22df517c59e5c4ffea678)直接编译原版 OrderBook 和 OrderPool。上游和本地分别编译同一份[回放驱动](../../common_replay.cpp)，以隔离同名 C++ 类型。
- [v2](../../../single_book/v2/order_book.hpp)使用 Abseil 瑞士表、单线程 PMR 订单池、价档树和侵入式双链。它是本次同机基线，原有 GCC 和自有 parser 的结果另存于[订单簿说明](../2026-12-01/README.md)。
- [v3](../../../single_book/v3/order_book.hpp)沿用瑞士表、PMR、双链和替单复用原节点。[每侧窗口](../../../single_book/v3/price_window.hpp)存稳定的档头指针，只有活跃价档分配档头。窗口内用两级 64 位位图找最优价，窗外和离网格价走有序表。订单回指档头；窗口重定位时搬指针并重建位图。该布局与上游直接内嵌档头有区别。v2 与 v3 的差异包含价档的分配布局。
- [v3.1 的队列策略](../../../single_book/v3/fifo.hpp)共用 v3 全部价格和 ID 索引逻辑。linked 在订单节点内保存两个指针。small4 在每个活跃档内嵌四个订单指针，长队列从 PMR 扩容，删除时移动句柄。deque 用 PMR deque、稳定槽地址与墓碑，两端清空即弹出，中部空洞至少 16 个且超过一半时压紧。links 将 32 位前后槽号和节点指针放进每票独立的连续链接表，订单节点仅存槽号；回收的链接槽可复用。
- 两阶段事前确定选择规则。第一阶段用 linked 比四个宽度，以全市场每次更新后取买一卖一的五轮中位耗时选窗口。第二阶段锁定宽度，四种 FIFO 重新打乱顺序各测五次。每次启动新进程，回放前按页读取映射，创建顶层池和空簿指针数组，然后计时至最后一条消息。首次建单票簿、扩池、窗口重定位和读取报价都在计时内。RSS 是整个进程的峰值，含约 823 MiB 的行情文件映射。
- 测试机为 WSL2 Ubuntu、Intel Core Ultra 5 125H、逻辑 CPU 10、Clang 20.1.2。全部目标统一 `-O3 -g -DNDEBUG -fno-omit-frame-pointer`，x86-64 加 `-mcx16`。WSL 中固定 vCPU 不能保证宿主物理核独占。
- `apply` 仅解析和改簿。`bbo` 每次有效更新后还读买卖一档并汇入校验和。`latency AAPL` 在共同 parser 已分派类型、locate 已命中后，计时覆盖业务字段解码、改簿至读取本地 BBO；单独报告全部 69,653 条更新的分位数，计入读钟开销。`parse` 两边只折入相同业务字段，本地解码器单独对照。逐笔打点、深度验证和 CPU 采样都是独立场次。

在自己的代码里，构造函数接收池和每侧宽度。池先于簿创建，最后销毁。

~~~cpp
std::pmr::unsynchronized_pool_resource pool;
itch::book::v3::OrderBook<> book(pool, 64);  // 双链；将 <> 换成 <itch::book::v3::SmallFour> 即可换队列
book.add(42165, 'B', 1620300, 200);
book.reduce(42165, 2);
auto order = book.find(42165);              // 还剩 198 股
~~~

在仓库根目录执行。系统依赖是 Clang 20、CMake、Ninja、Abseil 开发包和 Python 3。基准使用仓库固定的 itch5 子模块。使用新的结果目录可保留本次原始值。

解析器单测统一了字段和校验和。上游按协议表检查已知类型的精确帧长；本地路径检查帧边界和解码所需长度。两条解析路径的耗时包含各自实际执行的检查。订单簿之间的所有比较都强制使用上游 parser。

~~~bash
upstream=third_party/itch5-orderbook
git submodule update --init -- "$upstream"
git -C "$upstream" rev-parse HEAD
build=build/ob-common
cmake -S . -B "$build" -G Ninja -DCMAKE_CXX_COMPILER=clang++-20 \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DCMAKE_CXX_FLAGS_RELWITHDEBINFO="-O3 -g -DNDEBUG -fno-omit-frame-pointer" \
    -DITCH5_SOURCE_DIR="$(realpath "$upstream")"
cmake --build "$build" --target common_replay upstream_replay v3_fifo_test
ctest --test-dir "$build" -R order_book_v3_fifo --output-on-failure
data=../.local/market-data/20191230.BX_ITCH_50
python3 order_book/benchmarks/scripts/compare_books.py "$data" "$build" "$build/rerun" --cpu 10 --rounds 5
~~~

每个二进制的参数依次是行情、版本、窗口宽度、模式、范围。例如 `taskset -c 10 build/ob-common/common_replay "$data" linked 256 bbo all`。上游使用 `upstream_replay "$data" itch5 1024 bbo all`。[原始 CSV](runs.csv)按行保存轮次、有效更新数、两个摘要、RSS、重定位次数和纳秒分位数。[perf 第一次上手及复跑命令](PERF.md)
