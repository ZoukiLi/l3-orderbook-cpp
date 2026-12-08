# 单标的撮合基线 · 2026-11-26

沿用三单示例版本（`3d17fcc`）的价格优先、同价 FIFO 和挂单价成交规则，补上按客户单号撤单和拒单。借用书中配套 preview 的双路输出语义。普通 C++ 实现用 `map<价格, deque<挂单>>`，另用 `map<(客户号, 订单号), (方向, 价格)>` 定位活跃挂单。每次调用返回自己拥有的两个 vector，调用者可以保存结果；一个线程按受理顺序调用引擎。

撤单在相应价位内查找，保留其他挂单的先后。私有撤单回报的 `canceled` 是本次撤量，`remaining` 是撤后余量零。公共 CANCEL 也用来指示行情端移除一张完全成交的挂单。未知单、重复活跃单号、无效价格/方向和零数量只产生私有拒绝回报。原有 demo 和双向生命周期测试覆盖同价 FIFO、跨档、限价边界、部分成交、来单余量入簿、撤单归属和拒单。

## 怎样复跑

在该工作树根目录的 Ubuntu WSL 终端执行。以下 CPU 10 是本次使用的逻辑核。

```sh
cmake -S . -B build -G Ninja -DCMAKE_CXX_COMPILER=g++-14 -DCMAKE_BUILD_TYPE=Release \
  '-DCMAKE_CXX_FLAGS_RELEASE=-O3 -DNDEBUG -g -fno-omit-frame-pointer'
cmake --build build --target matcher_demo matcher_lifecycle matcher_bench
ctest --test-dir build -R '^matcher_' --output-on-failure
cd build
mkdir -p profile
for i in {1..5}; do taskset -c 10 ./matcher_bench throughput; done | tee profile/throughput.txt
for i in {1..5}; do taskset -c 10 ./matcher_bench latency; done | tee profile/latency.txt
taskset -c 10 perf stat -r 5 -e task-clock,context-switches,cpu-migrations,page-faults,cycles,instructions,cache-misses -o profile/stat.txt -- ./matcher_bench throughput
taskset -c 10 perf record -F 997 -e cpu-clock:u --call-graph fp -o profile/perf.data -- \
  bash -ec 'for i in {1..25}; do ./matcher_bench throughput; done'
perf report -i profile/perf.data --stdio --no-children -g none --percent-limit 1
```

## 测的是什么

单线程撮合及结果交付。输入在计时前构造，排除了网络、JSON 解析和终端输出。每块 177 条请求，从空簿挂 32 档、每档 4 单，各撤去第二单，部分成交一次，再跨档 16 次（每次成交 6 笔），块结束时簿回到空状态。买卖镜像交替。每轮预热 200 块，测 6,000 块，共 1,062,000 条请求，必得 2,226,000 条私有回报、2,124,000 条公开行情，程序自动核对。该合成负载刻意固定价位深度和成交笔数，真实流量中的深队列、突发或不同撤单分布需另测。

吞吐模式在整批前后读钟，包括返回容器析构和事件计数。延迟模式独立运行，围住每次 submit/cancel，计入结果构造，计时结束后才统计和销毁结果。它测的是服务时间；线上请求排队、网关处理、网络传播均在范围以外。

## 第一次测量

WSL2 6.6.87.2，Intel Core Ultra 5 125H，GCC 14.2.0，perf 6.8.12。五轮平均耗时分别为 **88.62、91.25、98.27、90.90、92.14 ns/请求**，中位数 **91.25 ns/请求，约 1,096 万请求/秒**。

| 路径 | 每轮样本 | p50（ns） | p99（ns） | 五轮 p99 范围（ns） |
|---|---:|---:|---:|---:|
| 挂单 | 768,000 | 62 | 148 | 141–177 |
| 撤单 | 192,000 | 77 | 168 | 151–185 |
| 一笔部分成交 | 6,000 | 80 | 276 | 269–303 |
| 跨两档、成交六笔 | 96,000 | 357 | 777 | 751–935 |
| 连续读两次钟 | 10,000 | 16 | 17 | 17–22 |

p50、p99 两列是各轮对应分位数的中位数。计时保留读钟开销。跨档请求同时生成 13 条私有回报和 12 条行情，比较其单请求耗时要同时看每次成交的笔数。

## 从耗时查到代码

1. **先看 CPU 花在哪里。** `perf record` 收到 2,480 个用户态 cpu-clock 样本，无丢样。按函数自身时间看，submit 为 31.77%，malloc 为 10.73%，cfree 为 6.41%，红黑树删除和插入再平衡分别为 5.48% 和 4.72%。编译器会将部分容器代码内联到 submit。采样覆盖整个进程（含预热）。本机 WSL 未提供 cycles、instructions、cache-misses 硬件事件，因此这组数据无法推算 IPC 或缓存未命中率。
2. **再查谁发起了分配。** 独立用 Valgrind DHAT 3.22 跑同一可执行文件，仅统计从 main 的正式回放调用点进入的分配栈。预热、输入构造和输出都分开。DHAT 下的运行时间不参与上表。

| 正式回放中的分配来源 | 堆分配次数 | 累计申请字节 |
|---|---:|---:|
| 私有回报 vector | 1,458,000 | 222,768,000 |
| 公开行情 vector | 1,452,000 | 189,792,000 |
| 活跃订单索引节点 | 768,000 | 49,152,000 |
| 价位及档内 deque | 576,000 | 132,096,000 |

从 build 目录复现堆归因：

```sh
valgrind --tool=dhat --num-callers=24 --dhat-out-file=profile/heap.json ./matcher_bench throughput
```

本机的工具在 `/tmp/itch-tuning/profile-tools/usr/bin/valgrind`，运行时设置 `VALGRIND_LIB=/tmp/itch-tuning/profile-tools/usr/libexec/valgrind`。DHAT 的 tbk 表示分配次数，tb 表示累计字节。按正式 replay 的调用栈归组，两个 `_M_realloc_append<ClientReport/MarketUpdate>` 路径合计 **291 万次，占 68.4%**；该比例描述分配次数。

## 下一步如何做第一个对照实验

只改变结果缓冲区的所有权：在实验版本让调用方提供两个可清空、可复用的 vector，保留现有按值返回入口。调用者要在复用前消费结果；需要保留一笔结果时仍可走原接口。两版均计算同样的完整回报和行情，价位、挂单、撤单索引和请求序列保持一致。

先逐事件核对再测，A/B 使用同一编译配置和 CPU，交替运行至少五轮。看每请求分配次数、整批吞吐、四类请求 p99 和每轮波动。如果分配下降但延迟没有稳定改善，就记录这个结果；接着查树操作和其他热点。当前数据是基线，优化收益要由下一次 A/B 实测给出。
