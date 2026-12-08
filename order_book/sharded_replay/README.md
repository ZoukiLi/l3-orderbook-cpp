# 多线程 L3 回放与订单节点池

同一份 2019-12-30 Nasdaq BX 全天行情，同一个 v2 订单簿。订单号索引、价格树、FIFO、ITCH 解码及买卖一档计算共用同一实现，每笔挂单节点实际为 56 字节。[实测报告](BOOK_RESULTS.md) · [实测原始数据](results/bx-20191230)

| 模式 | 节点从哪里来 |
|---|---|
| new | 默认系统 C++ 堆：每建一个节点就分配，删单时归还 |
| pmr | 每个工作线程独占一个标准库 unsynchronized_pool_resource，按需扩容；线程负责的所有股票共享这个池 |
| private / uniform | 每个工作线程独占已有的手写单线程 union 空闲链表池。private 按各自历史峰值定容，uniform 给每个线程同样的最大峰值容量 |
| shared | 使用 [shared_order_pool.hpp](../../util/memory/shared_order_pool.hpp)，每线程留本地空槽，公共池每批交换 64 个；容量按分块回放的同时活单上界加上本地缓存余量计算 |
| google | 使用与 new 相同的逐节点 new/delete 路径，进程全局加载 Google TCMalloc，使用 per-CPU 缓存 |
| node-libc / node-google | 在同样预加载 TCMalloc 的进程中，只替换 56 字节订单节点的 malloc/free。两个适配器有相同的调用方式，其他容器均继续使用 TCMalloc |

### 在 WSL 复跑

从项目根目录执行 `cmake --preset order-book` 和 `cmake --build --preset order-book --target book_pool_replay`。以下两步使用同一份 v2 簿与四个固定分片。第一步读取完整交易日，第二步从预分片数据验证回放。每线程占用一个允许的逻辑 CPU。

```bash
exe=build/ob-common/book_pool_replay
day=build/bx-day-4
"$exe" prepare ../.local/market-data/20191230.BX_ITCH_50 "$day" 4
"$exe" run "$day" shared audit
```

### 独立比较分配器

在 llcpp-lab 根目录运行，使用 Clang 20、支持 CMPXCHG16B 的 x86-64、CMake、Ninja 和 Ubuntu 的 libabsl-dev。Google 动态库使用先前定长池实验中构建的官方 tcmalloc 生产目标（提交 f3e085da6fe9a0943d9bbea66a19967c81c3b20e），带 pool_percpu 探针。上游及依赖提交见工作区 order-pool-lab/README.md。

```sh
cmake -S order_book/sharded_replay -B /tmp/qr-orderbook-node-build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++-20
cmake --build /tmp/qr-orderbook-node-build
exe=/tmp/qr-orderbook-node-build/book_pool_replay
feed=../.local/market-data/20191230.BX_ITCH_50
"$exe" prepare "$feed" /tmp/qr-orderbook-node-day 4
export GOOGLE_POOL_LIB=/tmp/qr-pool-google/out/libpool_google.so
python3 order_book/sharded_replay/measure_book.py "$exe" /tmp/qr-orderbook-node-day /tmp/orderbook-results --runs 8 --audits 3
```

若只跑一个分配器：`taskset -c 2,4,6,8 "$exe" run /tmp/qr-orderbook-node-day shared time`。把 time 换成 audit，会在日中检查完整 FIFO，并分别对新增、整单删除做分层延迟抽样。运行 google 时还需设置 LD_PRELOAD 为上述库，并将 GLIBC_TUNABLES 设为 glibc.pthread.rseq=0。正式计时使用独立进程；默认生成八组，请按机器拓扑调整 --cpus。

### 测量边界

- prepare 单线程按真实顺序扫描原始 BinaryFILE，逐笔计算节点增减、全市场同时活单峰值及每个分片的独立峰值。保留原始消息体，按 stock_locate % N 写入本地临时分片文件。文件是有交易所原始数据的本地派生物，不放入仓库。
- 回放计时覆盖读取已预热的分片文件、解码、节点分配和回收、价格档与索引更新、取 BBO 和分片同步。每 32,768 次全市场更新各线程对齐一次，限制各分片的行情时间偏离。预分片、建线程、定长池初始化与最后销毁在墙钟计时区间外。初始化时使用的内存仍计入峰值 RSS。这套实验专门测订单簿工作线程，未纳入网关或在线路由。
- 各子进程流式读取，不把整个行情文件映射进进程。进程峰值 RSS 取 Linux getrusage；匿名驻留峰值由父进程每约 20 ms 抽样 RssAnon。RSS 包含全部工作线程、价档、哈希表、库与输入缓冲，匿名驻留也可能包含已释放但分配器仍保留的页。两者均独立于“活单数 × 节点大小”。
- 多线程同时活单的安全上界等于每段内各片最大存活数之和，再取各段最大值。离线获得的容量只适用于这个交易日与这套分片规则。另一日或在线未知行情必须重估容量；pmr、new 和 google 可按需扩张。
- 正常轮逐分片核对更新数、每笔更新后的 BBO 滚动指纹和最终活单数。诊断轮每 128 个块另查一次完整价档、总量、FIFO 中的订单号、余量和入队序号，加收盘检查。参照来自单线程按原始顺序回放的同版簿；参照与各模式共用解析器和簿逻辑。
- p99 来自独立诊断轮。每个分片分别每 128 个新增 A/F 或整单删除 D 抽样一次，口径从工作线程解码到 BBO 就绪，含读钟。性能轮不逐笔读钟。worker CPU ns/update 来自工作线程 CPU 时间之和，可以与包含调度等待的墙钟吞吐互补。
