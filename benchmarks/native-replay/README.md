# 全自研 Nasdaq BX ITCH 5.0 多线程 L3 回放

在 Intel Core Ultra 5 125H 上，1 个解析线程加 8 个 worker 从空簿回放 2019-12-30 全天数据，9 轮耗时中位数 **330.9 ms**，每秒 **8,811 万输入帧、8,083 万次订单更新**。同机 itch5 原版固定 8 分片中位数 **448.1 ms**，整套回放吞吐比为 **1.35×**。下面给出调度和内存池各自的对照。

## 实现

- [批次调度](util/striped_batch_pool.hpp)使用每分片一条带锁 FIFO，解析线程发布任务后释放计数信号量，worker 轮转扫描并领取批次。[分片入口](order_book/ordered_pool_replay.hpp)为每个分片保留两块指针缓冲区。生产者可在上一批执行时填下一批；同分片要等上一批完成才能提交，保持股票内的输入顺序。一次提交至多 4,096 次更新。
- [定长节点池](util/memory/lane_slot_pool.hpp)为每个逻辑分片保留连续的槽位。已释放的槽用自身空间保存下一空闲槽指针；申请时先复用链首，没有已回收槽时才推进游标。首次分配按地址递增，启动时无需串起全部槽。释放先析构订单，再构造空闲指针。此处单个订单节点为 48 B，总容量为 1,048,576 个节点。分片串行交接后，另一 worker 可释放上一 worker 分配的节点；同时写同一池需要额外同步。
- 自研解析器在 mmap 上校验帧并传递消息指针，v3 订单簿使用侵入式 FIFO、按需分配的价格窗口页与[线性探测索引](order_book/single_book/v3/scalar_order_index.hpp)，初始 64 槽，超过 50% 负载时扩容。native_replay 只使用 C++20 标准库及 Linux 系统接口。Boost 和 itch5 都是可选的对照目标。

## 整日结果

同一份输入有 **29,156,757 帧、26,748,132 次订单更新、7,380 个簿**。每天收盘时无存活订单，另在 300 万帧、1,500 万帧处与原版核对逐价位、逐 FIFO 摘要，分别有 45,706 和 55,784 个存活订单。[校验记录](results/checks.csv)

| 模式 | worker | 中位数 ms | 百万输入帧/s | 百万订单更新/s |
|---|---:|---:|---:|---:|
| 自研单线程直接回放 | 0 | 1,245.2 | 23.42 | 21.48 |
| 自研多队列 | 1 | 1,222.4 | 23.85 | 21.88 |
| 自研多队列 | 2 | 603.6 | 48.30 | 44.31 |
| 自研多队列 | 4 | 419.6 | 69.49 | 63.75 |
| 自研多队列 | 8 | 330.9 | 88.11 | 80.83 |
| 自研单 FIFO，同一个自研池 | 8 | 324.1 | 89.97 | 82.54 |
| itch5 原版固定分片、全局 itch5 池 | 8 | 448.1 | 65.07 | 59.69 |

多队列相对自研单线程直接回放为 **3.76×**。同池单 FIFO 的中位数比多队列少 6.8 ms，因此整套引擎对 itch5 的差距不能单独归因于多队列。8 worker 多队列实测范围为 312.7–375.3 ms。中位进程 CPU 时间 1.899 s，峰值 RSS 中位数 898.2 MiB，其中包括已预读的输入映射。[逐轮计时](results/wall.csv) · [汇总](results/summary.csv)

### 同一套自研引擎的固定分片对照

这一组单独复测了四种调度路径，使用同一二进制、同一 v3 订单簿、每分片同一个类型的 LaneSlotPool、同一 locate 路由及双缓冲、同一批大小 4,096。1 个解析线程和 8 个 worker 使用上文相同的 CPU 绑定；固定模式下分片 i 始终由第 i 个 worker 执行。每种模式预热一次，再测 12 轮，每轮包含全部模式；四种运行次序位置各占三次。除全天收盘状态外，还核对了 1,500 万帧时有 55,784 笔活跃订单的状态摘要。

| 本组自研调度 | 全天中位数 ms | 百万订单更新/s |
|---|---:|---:|
| 共享单 FIFO（fifo） | 311.35 | 85.91 |
| 共享多队列（striped） | 325.62 | 82.15 |
| 固定分片，每分片单槽传批（fixed-slot） | 346.74 | 77.14 |
| 固定分片，每分片独立 FIFO（fixed-fifo） | 357.35 | 74.85 |

fixed-fifo 和共享单 FIFO 复用同一 ThreadPool 实现，区别是每分片固定一个单线程队列，或所有 worker 共享一个队列。fixed-slot 利用同一分片最多一批在途的约束，以一个槽和信号量直接交给专属 worker。在这台混合核机器的这组绑核下，共享单 FIFO 对两种固定版本均为 12 轮中 11 轮更快；相对较快的 fixed-slot，中位耗时少 10.2%。本组没有把耗时差分解到线程等待、核速差异或缓存迁移。请使用本组内的数据计算调度差异。[逐轮数据](results/scheduling.csv) · [复测脚本](bench/compare_scheduling.py)

按文末步骤准备好输入、二进制和绑核辅助库后，可复测这组数据：

```bash
python3 benchmarks/native-replay/bench/compare_scheduling.py --binary build/native/native_replay \
  --pins build/worker_pins.so --input "$data" --out build/scheduling.csv
```

**独立的内存池对照。** 保持自研多队列、8 worker、同一节点类型和容量，只替换分配器。每轮随机决定二者次序，1 轮预热、9 轮正式测量。建池列包含所有分片及其缓冲区的构造。合计列以每次运行的合计取中位数。

| 池 | 初始化 ms | 回放 ms | 初始化加回放 ms |
|---|---:|---:|---:|
| 自研游标 + 回收链 | 1.44 | 336.08 | 337.58 |
| Boost 1.83 simple_segregated_storage | 9.55 | 346.34 | 355.76 |

Boost 的 add_block 在初始化时把全部槽串成链，malloc/free 在链首摘挂。自研版将未用过的槽与回收槽分开管理。此组与上面的线程数矩阵分别运行。[分配器逐轮数据](results/allocator.csv)

**逐条更新延迟。** 单独编译的采样版本使用 3 个种子，每 2,048 输入字节随机选择一个候选位置，命中订单消息起始地址时记录。合并 39,055 个样本，以最近秩取百分位；计时器开销包含在样本中。

| 测量边界 | p50 | p95 | p99 | p99.9 |
|---|---:|---:|---:|---:|
| worker 开始应用到订单簿更新完成 | 60 ns | 201 ns | 403 ns | 782 ns |
| 解析线程路由到更新完成，含凑批和排队 | 338 µs | 538 µs | 1.199 ms | 2.508 ms |

此处是已预读文件的尽速回放。路由计时从解析器识别出订单帧后开始；生产行情到达、网络传输和写盘均不在该区间内。[各轮百分位](results/latency.csv) · [原始样本 11](results/samples-11.csv.gz) · [29](results/samples-29.csv.gz) · [47](results/samples-47.csv.gz)

## 环境与复现

Debian 13，Linux 6.12.35+deb13-amd64，Intel Core Ultra 5 125H，Clang 20，Release -O3、-mssse3、-mcx16、-fno-omit-frame-pointer。解析线程绑 CPU 2，worker 顺序为 3、6、0、8、9、10、11、12，覆盖不同核心类型。每个配置启动独立进程，先触碰输入映射的每一页，创建分片后再计时。计时包括线程启动、解析、更新、排空和 join；全簿摘要计算在结束计时后进行。每轮随机打乱配置顺序，round 0 为预热。不同主机应按拓扑修改 CPU 列表。

在仓库根目录执行，itch5 子模块固定在 c3d4592918c4ffb078d22df517c59e5c4ffea678。只构建自研版本时，可省去子模块及 ITCH5_SOURCE 参数。

```bash
git submodule update --init third_party/itch5-orderbook
src=benchmarks/native-replay
ref="$PWD/third_party/itch5-orderbook"
bash "$ref/scripts/fetch_sample.sh"
data="$ref/data/20191230.BX_ITCH_50"
flags="-mssse3 -mcx16 -fno-omit-frame-pointer"
cmake -S "$src" -B build/native -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS="$flags" -DITCH5_SOURCE="$ref"
cmake --build build/native -j
ctest --test-dir build/native --output-on-failure
build/native/native_replay "$data" striped 8 4096

cmake -S "$src" -B build/lat -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS="$flags" -DREPLAY_LATENCY=ON
cmake --build build/lat -j
cc -std=c11 -O2 -shared -fPIC "$src/bench/worker_pins.c" -pthread -ldl -o build/worker_pins.so
python3 "$src/bench/measure.py" --native build/native/native_replay --reference build/native/itch5_reference \
  --latency build/lat/native_replay --pins build/worker_pins.so --input "$data" --out build/results
```

输入大小 862,946,629 bytes，SHA-256 为 `65f68ea3b8a859c7ceeef81730b4d5ed3ee6d3b755b8df80c6573f56b7056a9a`。Python 测量脚本使用 Python 3.11 或更高版本，可用 `--prefix FILE` 附加已按帧截出的检查点。可选的 Boost 对照通过 CMake 的 `-DBOOST_POOL_INCLUDE=/path/to/include` 启用，再用 [compare_pools.py](bench/compare_pools.py) 运行生成的 own_pool_comparison 和 boost_pool_comparison。

硬件计数用独立的 `-DREPLAY_PERF=ON` 版本执行 3 轮，在回放区间用 perf 的控制管道启停，按 cpu_core / cpu_atom 分列 user-mode 原始计数及运行占比。事件包括 cycles、instructions、branches、branch-misses、cache-references、cache-misses。不同微架构的通用 cache 事件含义依赖 PMU。[原始 perf stat](results/perf.csv) · [采集脚本](bench/counters.py)
