# 从内存中的 ITCH 到下游可见的 L1 / L2 / L3

订单簿的公开处理入口接受一条完整消息体的只读视图。文件回放用 Linux `mmap(PROT_READ, MAP_PRIVATE)`，按两个字节的长度前缀切出视图。网络接收者只要完成包序检查、按网络协议切出消息体，也可以直接调用同一入口。核心处理代码没有文件描述符、socket 或文件路径。`mmap` 建立虚拟地址映射，首次访问某页时仍可能发生缺页；本实验把映射、预扫描和热回放分开记录。这个边界也能在开源项目的文件与 UDP 两条路径中看到。[本项目内存入口](book_feed.hpp) · [文件映射](../../itch/mapped_file.hpp) · [itch-orderbook 的入口设计](https://github.com/Other-Now/itch-orderbook#architecture-transport-agnostic-core)

## 跟一条消息走

读[参考簿](reference_book.hpp)时，先看三张有序表。按订单号找到一笔单，按买价或卖价找到它所在的价档。每档保存总余量和按到达顺序排列的订单号。成交 2 股时，`deduct()` 同时从订单和价档扣 2；整档归零时才删档。买卖价表均升序，买一从买表尾取，卖一从卖表头取。后文历史基准中的参考簿采用此前的扫描实现。

```cpp
// 启动时为一只股票配置容量和可接受的整数价格区间。
itch::fast::Book book(capacity, min_price, max_price, tick);
itch::fast::Publisher<1024> output;

// 每次处理一条已经划好边界的消息。不论缓冲区来自文件、网卡还是测试数组，调用相同。
const auto result = itch::fast::on_frame(body, stock_locate, book, output);
// published：已改簿并发布，可复用 body。ignored：跳过。full：尚未改簿，保留此帧重试。
```

对目标股票，生产者先预留 SPSC 槽，直接从原始字节解出整数填进最终槽位。按订单号更新簿后，把受影响价档的最新总量填进同一个槽，发布新的 L1 快照，最后以 release 更新队列写索引。消费者通过 `output.try_read(callback)` 在槽内读，回调结束前可以借用记录。输入端不逐条搬运原始 payload，输出端无需复制整簿或把临时消息叠放到几个队列。网络字节序转换、写订单节点、写环槽以及把 32 字节 L1 结果写入原子存储都是实际工作，已计入耗时。[划帧与原位解码](../../itch/itch_input.hpp) · [发布代码](book_output.hpp)

| 粒度 | 下游怎么使用 | 存储与更新 |
|---|---|---|
| L1 | `output.latest()` 返回带序号的买一卖一及数量；并发冲突可重试 | 单写者 SeqLock，每次成功改簿均更新，允许跳过中间状态 |
| L2 | 消费每条事件的 `levels`，按方向和价格设置最新总量，零量删档 | 一次改价替单最多影响两个档。自序号 1 连续消费可重建完整深度 |
| L3 | 消费同一事件的原类型、旧/新单号、方向、挂价及剩余量，维持逐单状态和队列次序 | 同一 SPSC 保序，满时显式背压；执行价和原挂价可以不同 |

SPSC 支持一个事件读者，快照支持多个读者。两条通道各带本地发布序号；慢读者可能在处理旧事件时看到较新的 L1。中途加入的 L2/L3 消费者需要已有基线或重新回放。写者线程还可以直接用 `find_ptr` 查单、用 `for_each_level` 和 `for_each_at` 就地遍历价档和档内 FIFO。节点借用最迟在下一次修改前结束。[核心订单簿](fast_book.hpp)

在小样本第 59 帧，AAPL 买单 42165 成交 2 股。示例输出的买一数量、162 美元买档总量和订单余量均从 200 变成 198。第 147 帧同一订单被删除，个单余量为 0，而该价档还有其他订单合计 10 股。演示只留一个队列槽，170 条更新触发 169 次满队列重试，消费序号连续。[完整示例](downstream_example.cpp)

## 怎样计时

`T0` 取在完整 ITCH 消息体已到内存、开始读取其类型及股票定位号之前。`T1` 取在 `on_frame` 成功返回之后，此时对应的 L1 和 SPSC 事件均已发布。`T2` 由独立消费者在拿到同一序号的环槽时读取。主指标 `T1 − T0` 包含选股、解码、改簿、两种发布和可能的满队列重试。`T2 − T0` 再体现消费者什么时候真正看到结果，消费者观察到环槽后，生产者也可能还没来得及取 T1。二者分别从 T0 算。

长度前缀的划帧、过滤掉的其他股票属于整段吞吐计时。每条目标更新的延迟从消息体入口算起。写者完成和读者排空各有一个吞吐计数。读盘、第一次触页、建簿、线程启动、统计分位数和终端打印都在延迟窗口之外。启动夹具预扫输入，确定本次实际最大活单数、价格带和价格步长，得到抽样帧位置；记录 `mmap_ns`、`inspect_ns`。实盘启动应使用配置的价格刻度、范围和容量。密集价档数组的空间随价格带扩大，每个刻度买卖两侧共用约 32 字节另加位图。价格带外、非法引用、容量耗尽会明确报错。[计时与回放](fast_replay.cpp)

GCC 14 的差分测试和 Clang 20 的 AddressSanitizer / UndefinedBehaviorSanitizer 均通过。测试逐条核对真实样本、12,000 次随机更新、60,000 次并发发布，以及满池替单、价位边界、满环重试。另有两个地址与寿命检查：划出的帧必须直接指向原缓冲区，原缓冲区被覆盖后，尚未消费的事件和簿内订单仍须正确。真实全市场文件和预筛选文件各核对 774 次更新。[最终验证输出及二进制哈希](results/verification.txt)

## 实测

Ubuntu 24.04 / WSL2，Intel Core Ultra 5 125H，GCC 14.2，`-O3 -DNDEBUG -march=native`。写者固定在 WSL 逻辑 CPU 2，独立消费者在 CPU 4。无逐条打点的进程测吞吐，独立进程用 `CLOCK_MONOTONIC_RAW` 测逐笔延迟。相邻两次读钟的中位数通常是 16 ns，未从结果中扣除。每轮随机交错各变体，真实数据 7 轮，合成数据 8 轮。表内延迟是各轮分位数的中位数，吞吐是各轮速率的中位数。

| 输入、实现 | 发布 p50 / p99 / p99.9（ns） | 消费者看到 p50 / p99（ns） | 写者每秒发布（百万条） |
|---|---:|---:|---:|
| 真实 AAPL 预筛选，参考簿 | 916 / 1,956 / 22,633 | 1,090 / 14,187 | 1.129 |
| 同一真实流，优化簿默认标量 | **137 / 426 / 770** | **281 / 20,172** | **7.601** |
| 同一真实流，手写 SSSE3 | 106 / 345 / 735 | 238 / 34,796 | 7.682 |
| 真实全市场输入，只维护 AAPL，默认标量 | 120 / 472 / 1,378 | 254 / 21,434 | 0.103 |
| 合成混合流，参考簿 | 27,771 / 114,907 / 213,158 | 28,131 / 122,642 | 0.031 |
| 同一合成流，优化簿默认标量 | **120 / 314 / 452** | **288.5 / 28,428** | **8.654** |

真实数据来自 2019-01-30 的同一段 Nasdaq 盘前行情。全市场 1,437,632 帧中只有 774 次 AAPL 改簿，预筛选文件有 844 帧，其中也是这 774 次更新。两种输入逐条对照参考簿，并得到相同的最终发布校验值、159 笔存单、买一 162.4200 × 55 和卖一 162.5800 × 450。全市场一行每秒扫描 **1.917 亿输入帧**，其中绝大部分只做定位号过滤。两份文件分别重复 32 次和 3 次，重复次数用于采样，真实行情样本量仍然是 774 次。合成流有 120,000 次 AAPL 更新、48,000 次异标的更新、两条目录消息，峰值 2,048 笔活单，包含七种簿事件。合成逐笔打点每八条取一条，八轮轮换偏移。[数据来源、提取命令和校验值](decoder_results.md)

消费者只做读槽、序号核对与轻量校验，基准在内存中尽快投递。发布 p99 可以是数百纳秒，与此同时消费者 p99 可以是数十微秒。这里包括队列积压和线程调度；临时落后并不一定填满 1,024 个槽。对照的同线程读环在预筛 AAPL 上是 47 / 114 ns 的发布 p50 / p99，换来的条件是消费者工作也占用写者线程。当前数据反映热回放，实际开盘微爆、网卡接收时间、策略运算和真实交易日尾延迟需要各自独立的测量。简历中的约 400 ns 没有公开分位数、线程拓扑或打点代码。

## 调优过程

1. **先保证每个变体做同样的工作。** 保留可查询的 `std::map` 参考簿，给它接上完全相同的解码、L1 发布、L2/L3 事件与消费者。逐条比对价档、FIFO、替单、成交量和通道序号。原版按订单逐行扫描求最优档和价档总量，基准覆盖了这个实际成本。下列结果不能用来推断“仅换一个容器”的收益。[差分测试](../../test/itch_fast_test.cpp)
2. **用 CPU 时间采样找到热点。** `perf record -e cpu-clock:u` 对两个本进程单线程回放进行真实采样。参考簿 **62.10%** 的样本落在红黑树迭代器推进函数内，另有 12.79% 落在 `ReferenceBook::best()`。于是把价档总量和最优价改为随每次更新增量维护，订单放在预分配池，订单号通过开寻址平铺表找到池下标。同价用侵入式 FIFO 保留顺序。快版的样本转到 `on_frame`、增单、删单和替单。[参考热点](results/perf-hot-reference.txt) · [优化后热点](results/perf-hot-fast.txt)
3. **单独验证结构选择。** 撤空最优档后，下个活跃档距离 1 tick 时，两级位图和顺序找相邻档分别为 8.94 / 8.49 ns/更新；距离 4,096 ticks 时是 **10.09 / 1,043.01 ns**。用同一个哈希函数做 16,384 笔活单的随机 ID 查询，平铺表和标准哈希分别是 **6.38 / 9.82 ns**。标准容器用节点句柄复用节点后，换键从 53.03 降到 40.09 ns，接近平铺表的 38.12 ns。这些是结构专测每轮平均成本的中位数。[结构专测与七轮原始数据](structure_results.md)
4. **尝试显式 SIMD 与分支提示。** SSSE3 每次取 16 字节，用 `pshufb` 重排两个大端字段，再取回通用寄存器做哈希和整数运算。反汇编显示 GCC 已对部分标量载入生成 `movbe`，替单中相邻的两个 ID 甚至已自动向量化。提示版把 A 新增当成热分支、其他股票当成冷分支。预筛 AAPL 上 SIMD 的发布 p99 从 426 降到 345 ns，吞吐从 7.601 到 7.682 百万更新/s；混合合成流的吞吐从 8.654 到 8.486。仅加提示的合成流吞吐为 8.961，预筛 AAPL 为 7.560。分布局部生效，轮次范围也有交叠。默认选择普通标量源码，保留两个可独立打开的开关。[逐字段的汇编及纯解码实验](decoder_results.md)
5. **把硬件计数、模型和计时分开。** `perf stat` 实际取得 task-clock、切换、迁核和缺页。这个 WSL guest 未暴露 CPU PMU，cycles、instructions、cache-misses 和 branch-misses 均显示 `<not supported>`，因此没有本机实测 IPC 或分支预测失败率。对一个独立的 20,000 更新、256 活单工作集，用 Cachegrind 只模拟单线程计时循环。参考簿/快版分别执行 314,133,591 / 10,195,839 条模型指令，D1 读写未命中分别为 49,298 / 64,481。快版减少的是反复遍历产生的总工作量，模型中 D1 miss 绝对数还更高。提示版的模型条件分支误判计数从 112,045 降到 89,005，这仍然不能代替真实 CPU 的预测器计数。[perf 原始输出](results/perf-stat.txt) · [模型计数](results/cachegrind.tsv) · [模型指令热点](results/hot-instructions.tsv)

第一轮先以读入 vector 的基准检查整条链路，在 `results/mixed.jsonl` 留下原始记录。最终版改用 `mmap`，并把写者发布吞吐与消费者排空吞吐分列，抽样轮次错开，避免给未选股票反复读时钟。上表全部来自新版 `replay-*.jsonl`。映射方式、抽样方式与运行轮次都变了，所以两阶段数据不用于单独估算 `mmap` 的收益。[全市场全部变体](results/replay-market.tsv) · [预筛 AAPL 全部变体](results/replay-aapl.tsv) · [混合压力流全部变体](results/replay-mixed.tsv)

## 从全新 Linux 检出开始

从仓库根目录执行下面两条命令。完整 SIMD 对照使用支持 SSSE3 的 x86-64 Linux，依赖 Bash、CMake 3.28 或以上、Ninja、GCC 14、Python 3 及 curl。首条命令从 Nasdaq 官方归档取前 16 MiB，生成三份真实样本和一份合成负载，逐个核对 SHA-256。另一台 Linux 已有同一段压缩数据时，可将文件路径作为首条命令的参数。

```bash
bash experiments/itch/prepare_data.sh
bash experiments/itch/run_benchmarks.sh
```

新测结果在 `.cache/itch/results/`，可与本目录 `results/` 的 WSL 基线逐项对照。脚本默认将写者、读者绑到逻辑 CPU 2、4。用 `taskset -pc $$` 查看当前允许使用的 CPU，结合 `lscpu -e=CPU,CORE,SOCKET` 选择两个不同物理核，用 `ITCH_WRITER` 和 `ITCH_READER` 覆盖。使用其他编译器时可设 `CXX=g++` 或 `CXX=clang++`，构建和硬件差异应记录在比较结果中。

## 单独运行测试和性能分析

以下命令从 `llcpp-lab` 目录执行。正式测量与测试分别构建，测量包含所有相同的运行时校验。

```bash
data=../.local/market-data/nasdaq-itch-20190130
bin=/tmp/itch-tuning/build
cmake -S . -B "$bin" -G Ninja -DCMAKE_CXX_COMPILER=g++-14 -DCMAKE_BUILD_TYPE=Release \
  '-DCMAKE_CXX_FLAGS_RELEASE=-O3 -DNDEBUG -march=native -g'
cmake --build "$bin" --target itch_downstream_demo itch_fast_test itch_fast_replay
"$bin/itch_downstream_demo" "$data/AAPL-first-4000000-gzip-bytes.itch"
"$bin/itch_fast_test" "$data/all-first-16777216-gzip-bytes.itch" AAPL
"$bin/itch_fast_replay" "$data/AAPL-first-16777216-gzip-bytes.itch" AAPL --writer 2 --reader 4
bash experiments/itch/run_benchmarks.sh
bash experiments/itch/run_profile.sh
```

`run_benchmarks.sh` 检查同一输入所有配置的最终序号数量、事件校验和与盘口。JSONL 保存每次试验的分位数、耗时、哈希、重试、缺页和上下文切换，旁边的 TSV 是汇总。`run_profile.sh` 需要 Linux perf 和 Valgrind/Cachegrind 的头文件与程序。另可在支持 PMU 的 Linux 上对同一命令运行 `perf stat -r 7 -e cycles,instructions,branches,branch-misses,cache-references,cache-misses -- ...`，从 cycles 与 instructions 求 IPC。CPU 时间热点用 `perf record -e cpu-clock:u -F 997`，再运行 `perf report --stdio --no-children --sort=symbol --percent-limit 1`。这次热点采样使用 `run_profile.sh` 的固定输入、`--inline --writer 10 --sample 0`，参考版 32 遍，快版 512 遍。`perf stat` 的计数覆盖进程启动和输入预扫；JSONL 中 `writer_faults` 等仅覆盖各遍写者回放循环。
