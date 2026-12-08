# ITCH L3 订单簿

| 想做什么 | 从哪里开始 |
|---|---|
| 看一只股票如何加单、撤单或成交 | [single_book](single_book/) 按 v1、v2、v3 划分，共用 [types.hpp](types.hpp) 中的订单、价档与报价类型 |
| 看一条行情如何找到对应股票 | [market_books](market_books/v1/market_books.hpp) 按 `stock_locate` 路由，并管理每只股票的簿 |
| 看四个线程如何共用节点池 | [sharded_replay](sharded_replay/README.md) 用离线分片回放 v2。每只股票由一个线程按序更新 |
| 在第 N 次更新后查某一笔订单 | [tools/replay.cpp](tools/replay.cpp)，可执行文件 `order_book_replay` |
| 验证订单余量、价档总量和 FIFO | [tests](tests/)，其中 [historical_correctness.cpp](tests/historical_correctness.cpp) 对真实行情逐笔比较 v1 和 v2 |
| 在相同 parser 下对比 v1、v2、v3 和 itch5 的性能 | [benchmarks/common_replay.cpp](benchmarks/common_replay.cpp)，本地实现用 `common_replay`，上游对照用 `upstream_replay` |

## 从 v2 开始读

输入层在项目根目录的 [itch/](../itch/) 下。[mapped_file.hpp](../itch/mapped_file.hpp) 提供只读文件映射，[itch_input.hpp](../itch/itch_input.hpp) 负责本地划帧和解码。单票簿接收订单号、价格和股数等字段。比较不同簿实现的 `common_replay` 统一使用上游 itch5 parser；`native-parser` 是单独测本地解码的选项。

先读[市场入口](market_books/v1/market_books.hpp)。行情文件通过 `mmap` 映射到内存，每帧前有两字节大端长度。`select(frame)` 处理目录消息 R，并返回需要改簿的 `stock_locate`。`apply_frame(locate, frame)` 解码并更新这只股票，返回簿的引用，调用 `best()` 即可读取买一、卖一及其总量。订阅多票时共用同一次扫描。每个市场实例对应一个交易日和一个写线程。

| 单票簿 | 按订单号查询 | 单个价档内的 FIFO | 订单节点分配 |
|---|---|---|---|
| [v1](single_book/v1/order_book.hpp) | 有序表 | 按到达序号排序的有序表 | 标准容器自行分配 |
| [v2](single_book/v2/order_book.hpp) | Abseil 瑞士表保存节点指针 | 节点保存前后指针和所属价档位置 | 市场层共享一个标准库单线程 PMR 池 |
| [v3](single_book/v3/order_book.hpp) | Abseil 瑞士表保存节点指针 | 默认侵入式双链，近价窗口直接存总量、队首和队尾 | 市场层共享单写者定长槽池，按每块 1,024 单扩充 |

三版都在改订单时同步更新档内总股数。v1、v2 分别为买卖两侧维护有序价档树，v3 使用近价窗口与溢出树。市场层以 `MarketBooks<Book>` 在编译期选择簿类型，65,536 个指针槽按 locate 路由，首次挂单成功才登记簿。v2 与 v3 都允许跨股票复用同一写线程回收的订单节点。

## 运行测试和测速

在 Linux 或 WSL 的 `llcpp-lab` 根目录运行。已有 `build/ob-common` 时可以从构建命令开始。首次配置需要 Clang、CMake、Ninja、Abseil 和 [itch5 的固定版本源码](https://github.com/danielsezhang/itch5-orderbook/tree/c3d4592918c4ffb078d22df517c59e5c4ffea678)。示例使用已经解压的 2019-12-30 [Nasdaq BX 行情](https://emi.nasdaq.com/ITCH/Nasdaq%20BX%20ITCH/)。

```bash
git submodule update --init --recursive

cmake --preset order-book
cmake --build --preset order-book
ctest --preset order-book

# 将官方样本解压，或从原机器复制未压缩文件；这里也可以填绝对路径。
data=../.local/market-data/20191230.BX_ITCH_50
build/ob-common/common_replay "$data" v2 1024 apply all
```

最后一行测 v2 全市场的解析和改簿。换成 `linked 1024 apply all` 测 v3 默认双链实现，换末尾的 `all` 为 `AAPL` 测单票。1024 是统一入口的窗口宽度参数，v1、v2 使用价档树，会忽略它。输出 CSV 的前四列依次是回放秒数、帧数、改簿次数和已建簿数。`apply` 从解析首帧到处理完末帧计时，文件映射预触在计时前；`bbo` 会额外逐次读取最优买卖报价。

要核对真实数据的状态，用 `build/ob-common/historical_correctness "$data" AAPL MSFT`。要在给定更新数查单，用 `build/ob-common/order_book_replay "$data" AAPL --at N --order 42165`，将 N 换成数字。

## 运行 itch5 原版

[完整源码](../third_party/itch5-orderbook)固定在上游提交 `c3d4592`。在仓库根目录用上游自己的 CMake 构建，下面的 x86-64 命令启用 16 字节 CAS，只构建测速程序。行情路径沿用上面的 `data`。

```bash
cmake -S third_party/itch5-orderbook -B build/itch5-original -G Ninja \
  -DCMAKE_CXX_COMPILER=clang++-20 -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_FLAGS=-mcx16 -DITCH_BUILD_TESTS=OFF
cmake --build build/itch5-original --target itch_ingest itch_alloc_latency
build/itch5-original/itch_ingest "$data" 1 1 4
```

`1 1 4` 表示每项测一轮，分片分别用 1、4 个线程。这个入口由原作者实现，输出解析、顺序回放和分片回放的吞吐。要只比较簿的实现，用项目 preset 生成的两个程序，对同一份行情运行 `common_replay "$data" linked 1024 apply all` 和 `upstream_replay "$data" itch5 1024 apply all`。

## 以前的实验

批量比较及采样脚本在 [benchmarks/scripts](benchmarks/scripts/)，原始读数和复现步骤按日期保存在 [benchmarks/results](benchmarks/results/)。

- 11 月 29 日的[固定容量池与队首成交](benchmarks/results/2026-11-29/RESULTS.md)。
- 12 月 1 日的[v1/v2 自有 parser 和多票订阅](benchmarks/results/2026-12-01/README.md)，旧基准 `historical_benchmark` 可按需单独构建。
- 12 月 2 日的[窗口与 FIFO](benchmarks/results/2026-12-02/V3_RESULTS.md)、[定长订单池与内嵌价档](benchmarks/results/2026-12-02/fixed-slots/README.md)及 [perf 实测](benchmarks/results/2026-12-02/PERF.md)。
- 12 月 3 日的[纯改簿耗时归因](benchmarks/results/2026-12-03/apply/README.md)和[运行顺序对照](benchmarks/results/2026-12-03/run-order/README.md)。
