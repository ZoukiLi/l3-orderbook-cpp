# 客户端 L3 订单簿 v2

v2 按 ITCH 公布的订单号重建可见订单。单只股票由一个线程按序更新。订单节点放在项目的手写 union 池里；瑞士表将 ID 映射到节点地址。节点记住价档迭代器和同价前后邻居。部分成交只查一次 ID 就能扣两处股数，完全撤单可直接从队中部摘除，替单可以复用原槽并重新排到队尾。两侧有序价档接受完整的 32 位 ITCH 整数价格。价档初次出现和消失仍有树节点分配与释放。[实现](https://github.com/ZoukiLi/llcpp-lab/blob/ead77bd80503c3e3441a49ddacd2589e42e8bf6f/order_book/v2/reference_book.hpp) · [手写池](https://github.com/ZoukiLi/llcpp-lab/blob/ead77bd80503c3e3441a49ddacd2589e42e8bf6f/util/union_mem_pool_hand.hpp)

构造参数是同时活单的容量，默认 65,536；耗尽会报告错误。测试覆盖满池替单、容量失败后的状态、同价重新排队、非队首成交、两侧清空和池槽复用。[生命周期测试](https://github.com/ZoukiLi/llcpp-lab/blob/ead77bd80503c3e3441a49ddacd2589e42e8bf6f/order_book/v2/lifecycle_test.cpp)

## 两个行情客户端的做法

- Other-Now 的 MBO 模式把逐笔订单放在池中，用双向 FIFO 和回指直接摘单。作者另有按价汇总的 MBP 模式。同样能给出 BBO，只有逐笔模式保留订单排队位置。本项目要支持按 ID 和同价队列查询，采用逐笔结构。[Other-Now/itch-orderbook](https://github.com/Other-Now/itch-orderbook#design-the-central-tension)
- Zhang 的 Nasdaq BX 回放用滑动价格窗口和位图管理盘口附近的价档，窗口外用有序表。作者报告该交易日纳入统计的普通成交 E 全部命中最优档队首。核对源码后确认，只有查到订单的 E 进入队首统计，带成交价的 C 参与差分校验。我们的独立实验将试探扩展到 E/C，完整 ID 相等才采用，否则按 ID 查瑞士表。部分成交命中时可完全省去索引访问，整单归零仍需从 ID 表删除。后续需用更长行情检验窗口覆盖率和重定中心成本，本次 v2 保留有序价档。[上游历史校验源码](https://github.com/danielsezhang/itch5-orderbook/blob/c3d4592918c4ffb078d22df517c59e5c4ffea678/tests/historical_tests.cpp#L45)

## 输入与计时

真实数据取 2019-01-30 Nasdaq 文件的前 16 MiB 压缩数据中筛选的 AAPL，覆盖美东盘前，844 帧、774 次改簿、最多 159 笔活单。199 笔 E 全在最优档队首，111 笔是部分成交。合成压力流固定种子 7，每五次事件插入其他股票帧，120,000 次改簿、最多 2,048 笔活单，包含 10,858 次替单。在 21,613 笔 E/C 中仅 19 笔命中最优档队首，10 笔是部分成交。合成输入用于检验回退路径和混合增删；它不模拟真实成交概率。[数据准备](https://github.com/ZoukiLi/llcpp-lab/blob/ead77bd80503c3e3441a49ddacd2589e42e8bf6f/experiments/itch/prepare_data.sh)

四个版本共用同一个内存映射、标的过滤、解码器和最优价查询。v1 用有序表；std 对照与 v2 共用池、链和每单的价档位置，只将 ID 表换为使用同一 Abseil 哈希函数的 libstdc++ unordered_map；v2 默认按 ID 查瑞士表；touch 另启成交队首试探。每个版本逐条核对 BBO、活单数、相关订单在簿状态，以及受影响价档的总量和 FIFO 中每笔订单的 ID、剩余股数、到达顺序。四版本输出在真实和合成回放中逐行散列一致，短真实片段另外有独立 Python 参考簿验证。[回放基准](https://github.com/ZoukiLi/llcpp-lab/blob/ead77bd80503c3e3441a49ddacd2589e42e8bf6f/order_book/feed_benchmark.cpp) · [独立校验](https://github.com/ZoukiLi/llcpp-lab/blob/ead77bd80503c3e3441a49ddacd2589e42e8bf6f/order_book/query_test.py)

整段均值从内存中的帧开始，到改簿、读取本地 BBO 并累计校验和，包含无关帧的过滤；单笔分位数另外运行，从过滤后的有效帧解码前到取出 BBO，包含计时器影响。每轮空簿起步，正式计时排除构造、析构、打开文件、预热和输出。快照发布、队列、网络传输和下游调度均在计时范围之外。固定 WSL 逻辑 CPU 10，GCC 14.2、Ubuntu Abseil 20220623.1，四版本平衡轮换 8 轮；真实片段每轮回放 512 遍，合成流 8 遍，均为重复回放。队首额外做同一进程内的 16 组相邻 AB/BA 短程配对。

## 2026-11-29 实测

单位为 ns/次有效更新。整段均值、单笔 P99 和 P99.9 各取 8 轮的中位数，各列独立统计；高分位来自另一次带逐条打点的运行。

| 实现 | AAPL 整段均值 | AAPL P99 | AAPL P99.9 | 合成整段均值 | 合成 P99 | 合成 P99.9 |
|---|---:|---:|---:|---:|---:|---:|
| v1 有序表 | 88.49 | 273 | 603 | 480.19 | 859 | 1860.5 |
| 池、FIFO、标准哈希 | 59.38 | 250 | 497.5 | 140.21 | 475.5 | 949 |
| v2 池、FIFO、瑞士表 | 51.33 | 201 | 1089.5 | 152.45 | 389 | 874 |
| v2 加队首试探 | 57.18 | 221.5 | 1159.5 | 152.61 | 385 | 811.5 |

v2 相对 v1 的整段均值约快 1.72 倍和 3.15 倍，两份输入的八轮同轮比较均领先。真实片段的 P99 降低，P99.9 升高。标准哈希对照已经获得大部分改进，不能把全部加速归给瑞士表。合成流上，瑞士表的八轮独立中位数高于标准表，同轮比较却有七轮领先，说明运行时段对墙钟计时有显著影响。[原始 128 行](results/runs.csv)

**队首策略保留作实验，正常回放仍直接查 ID。** 真实片段中成交命中率 199/199，但这些成交只占 774 个事件的一部分，有 88 笔整单成交仍需删除 ID。四版本轮换时试探没有稳定收益；额外同进程的 16 组配对中，真实样本有 12 组更快，耗时变化中位数为 −8.6%，合成流只有 5 组更快，中位数为 +10.3%。这能解释数据分布如何影响方向，限于单个盘前片段和 WSL 调度，尚不足以作为所有标的的默认策略。[配对原始值](results/pairs.csv)

**perf 看到的开销。** 对合成流跑 48 遍，分别使用 `perf stat` 和 `perf record -e cpu-clock:u -F 997`。统计整个进程，包含开池、首轮预热和释放，与上表计时边界略有不同。

| 采样项 | v1 | v2 默认 |
|---|---:|---:|
| 每次 perf stat 运行的用户态 task-clock | 1792.46 ms | 679.03 ms |
| 红黑树删除再平衡 / 插入再平衡 | 9.19% / 5.84% | 两项各低于 1% 展示阈值 |
| malloc / cfree | 2.16% / 1.89% | 两项各低于展示阈值 |
| 事件分派 apply（含内联操作） | 47.54% | 32.40% |
| 单独归到 add 的自耗时 | 17.58% | 27.22% |

v2 中 replace 占 11.98%，ITCH 解码占 7.99%。树维护和通用分配在采样中的比重明显降低；新簿总耗时下降后，add 所占比例变高并不说明 add 变慢。要继续做实，值得分开测“挂到已有价档”和“新建价档”，再决定价格窗口的收益。WSL 此次不能提供 cycles、instructions 或 cache-misses 硬件事件，缺少将变化归因到缓存未命中的证据。多组 wall time 与 task-clock 差距明显，应在裸机及更长真实输入上复核尾延迟。[计数和热点原始摘录](results/perf.txt)

ASan、UBSan 下验证了生命周期测试、170 次真实更新及 120,000 次合成回放。四种配置的逐笔输出 SHA-256 在真实和合成输入上分别为 `4ab645aba8bcfbf9e3019db0997273db00943d9580207085832bf066a00ad80b`、`6e3a3a01e5b79ae8f41f770ade3449f37a4407e7586a791d4d12d7881f53e3fe`。

## 在历史提交 ead77bd 上复跑

在 Linux 安装 GCC 14、CMake、Ninja、Python、perf 和 Abseil 开发包（Ubuntu 为 `libabsl-dev`），从仓库根目录运行。WSL 本机使用系统包。选择其他可用核时在命令末尾调整编号。

```bash
for name in v1 v2 std; do
    version=$name
    std_index=OFF
    if [ "$name" = std ]; then version=v2; std_index=ON; fi
    cmake -S . -B "build/ob-$name" -G Ninja -DORDER_BOOK_VERSION="$version" \
        -DORDER_BOOK_BENCH_STD_INDEX="$std_index" -DCMAKE_CXX_COMPILER=g++-14 \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        -DCMAKE_CXX_FLAGS_RELWITHDEBINFO="-O3 -g -DNDEBUG -march=native -fno-omit-frame-pointer"
    cmake --build "build/ob-$name" --target order_book_replay order_book_feed_bench
done
cmake --build build/ob-v2 --target order_book_v2_lifecycle
ctest --test-dir build/ob-v2 -R '^order_book' --output-on-failure
data=../.local/market-data/nasdaq-itch-20190130
python3 order_book/query_test.py build/ob-v2/order_book_replay "$data/AAPL-first-4000000-gzip-bytes.itch"
python3 order_book/compare_feed.py build/ob-v1/order_book_feed_bench \
    build/ob-v2/order_book_feed_bench build/ob-std/order_book_feed_bench \
    "$data/AAPL-first-16777216-gzip-bytes.itch" "$data/AAPL-synthetic-120000.itch" \
    .cache/itch/ob-rerun --cpu 10
```
