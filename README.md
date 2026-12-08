# Nasdaq ITCH 5.0 多股票 L3 订单簿

[当前实现与 Linux 实测](benchmarks/native-replay/README.md) · [逐轮吞吐](benchmarks/native-replay/results/wall.csv) · [延迟采样](benchmarks/native-replay/results/latency.csv) · [同池调度对照](benchmarks/native-replay/results/scheduling.csv)

解析线程按股票编号分片，按批提交行情。工作线程可接手不同分片，同一分片始终按输入顺序改簿。每个分片独占定长订单节点池，分配和回收无需加锁。

在 Debian 13 上，1 个解析线程、8 个工作线程回放完整交易日的 Nasdaq BX 行情。共享多队列模式吞吐为每秒 8,083 万次订单更新。单独采样的改簿耗时为 P50 60 ns、P99 403 ns。从路由开始计算、包含凑批与排队的延迟为 P50 338 µs、P99 1.199 ms。构建命令、输入校验和、线程绑定及各组对照见上方实验报告。

## 早期实现与对照

### 源码从哪里读

- [itch/](itch/) 管协议和输入。`MappedFile` 只读映射文件，本地 parser 用 `span` 借用消息字节，按需解码成整数。分片基准的准备阶段另写分片文件，工作线程将分块读入缓冲区。因此“零拷贝”描述从缓冲区解析消息的边界。
- [order_book/single_book/](order_book/single_book/) 管单票订单状态，[market_books/](order_book/market_books/) 管 locate 路由，[sharded_replay/](order_book/sharded_replay/) 管多线程回放。每个股票固定一个写者，回放线程不跨股票簿抢单。
- [util/memory/](util/memory/) 管可独立使用的内存池。[跨线程共享池](util/memory/shared_order_pool.hpp) 的快路径从本地空闲链表取槽。v3 专用的[单写者节点池](order_book/single_book/v3/node_pool.hpp) 与价格窗口一起留在 v3。订单号索引在本项目使用 `absl::flat_hash_map`。
- [order_book/benchmarks/](order_book/benchmarks/) 放单线程同口径对照，[tests/](order_book/tests/) 放状态与 FIFO 正确性检查。[分片性能报告](order_book/sharded_replay/BOOK_RESULTS.md) 单列准备成本和计时边界。

### Linux / WSL 构建与编辑

完整 preset 用于支持双字 CAS 的 x86-64 Linux / WSL。安装 CMake 3.28+、Ninja、Clang/clangd 20 和 Abseil 开发包。原版 [itch5-orderbook](third_party/itch5-orderbook) 是固定提交的 Git 子模块，换机器时可用 `git clone --recurse-submodules`。在已有仓库里运行

```bash
git submodule update --init --recursive
cmake --preset order-book
cmake --build --preset order-book
ctest --preset order-book
```

要跑作者自己的 `itch_ingest`，见[原版构建命令](order_book/README.md#运行-itch5-原版)。

也可在 VS Code 的 WSL 窗口执行 **CMake: Select Configure Preset**，选 `order-book`，再执行 **CMake: Configure**。clangd 与 CMake 共用 `build/ob-common/compile_commands.json`。单线程运行 `build/ob-common/common_replay FILE linked 1024 apply all`，分片运行见[四线程命令](order_book/sharded_replay/README.md)。

### 撮合与随书实验

客户端簿从 ITCH 接收成交事实；撮合器接收新委托，自行决定与对手盘哪些订单成交。价格窗口、价档 FIFO 和订单号索引可以复用，交易所还需单独处理穿过多个价档、部分成交、余量挂单和双方回报。当前把[撮合器](experiments/matcher/v2/engine.hpp)作为独立规则实验：用朴素参考器和优化版对相同输入逐笔比较双方回报及公开更新，含 [50,000 条固定种子合成请求](experiments/matcher/v2/differential_test.cpp)。

随书网络交易所演示保存在 [experiments/preview/](experiments/preview/README.md)，可用 `-DLLCPP_BUILD_BOOK_PREVIEW=ON` 构建。[基础组件练习](docs/UTILS.md)和[逐章历史报告](docs/PROJECT_REPORT.md)保留原有实验记录。
