# v1/v2 的市场订阅回放

在仓库根目录使用 GCC 14、CMake、Ninja 和 Abseil 开发包（Ubuntu 的 `libabsl-dev`）。输入是从交易日开头开始的未压缩 BinaryFILE。可从 [Nasdaq BX 样本目录](https://emi.nasdaq.com/ITCH/Nasdaq%20BX%20ITCH/) 获取 `20191230.BX_ITCH_50.gz` 并用 `gzip -dk` 解压。

```bash
cmake -S . -B build/ob-market -G Ninja -DCMAKE_CXX_COMPILER=g++-14 -DCMAKE_BUILD_TYPE=Release
cmake --build build/ob-market --target historical_benchmark historical_correctness order_book_replay
data=../.local/market-data/20191230.BX_ITCH_50
build/ob-market/historical_correctness "$data"
build/ob-market/historical_correctness "$data" AAPL MSFT
for v in v1 v2; do
    build/ob-market/historical_benchmark "$data" --book "$v" --symbol AAPL --runs 3
    build/ob-market/historical_benchmark "$data" --book "$v" --all --runs 3
done
```

- [正确性](../../../tests/historical_correctness.cpp) 让两个版本处理相同的改簿事件，逐笔核对最优报价、活单数、受影响的 ID、旧档和新档。文件约 25%、50%、75% 及结尾处对所有已建簿核对完整价档、FIFO 顺序与股数。两版共用解码器。另可用 `--self-test` 检查已知的两票隔离、替单排队和清档结果。
- [性能](historical_benchmark.cpp) 先预热一次，每轮从空簿开始。整段计时从扫描已映射文件到最后一帧处理完，包含订阅过滤、建簿、解码、更新、读取本地 BBO 和校验和。输出全体帧每秒及命中更新每秒，两者共用整段墙钟时间。单票另外回放一次，对每次命中从解码前到本地 BBO 就绪分别打点，输出 P50、P99。没有队列发布或网络收发。
- [手动查询](../../../tools/replay.cpp) 支持 `order_book_replay FILE SYMBOL --at N --order ID`，N 表示该股票已完成的更新数。查询版在配置时以 `-DORDER_BOOK_VERSION=v1` 或 `v2` 选择；基准在命令行选版本。
- [2026-11-29 历史实验](../2026-11-29/RESULTS.md) 保存了旧版固定容量池的代码版本、原始测量和 perf 结果。

## 2019-12-30 Nasdaq BX 全日结果

2026-12-01 在 WSL Ubuntu 24.04、GCC 14.2（`-O3 -DNDEBUG`）实测。四个配置串行运行，均用 `taskset -c 10` 固定到逻辑 CPU 10，每个配置预热一遍，吞吐取五遍中位数。原始文件 862,946,629 字节；官方 gzip 文件的 SHA-256 为 `b7a56dafeaa8300308e24828b21f5595909b0fff3b5182b5c2f160917f76302f`。

| 订阅 | 单票簿 | 实际更新数 | 扫描完整文件耗时 | 全文件帧/秒 | 有效更新/秒 | 命中 P50 / P99 |
|---|---|---:|---:|---:|---:|---:|
| AAPL | v1 | 69,653 | 0.162 s | 179.96 M | 0.430 M | 91 / 309 ns |
| AAPL | v2 | 69,653 | 0.181 s | 160.93 M | 0.384 M | 93 / 371 ns |
| 全市场 | v1 | 26,748,132 | 8.312 s | 3.51 M | 3.22 M | — |
| 全市场 | v2 | 26,748,132 | 4.858 s | 6.00 M | 5.51 M | — |

四组都扫描了 29,156,757 帧。全市场建立 7,380 本簿，v2 的整段吞吐是 v1 的 1.71 倍。只关注 AAPL 时，约 0.24% 的帧触发改簿，这次 v1 的吞吐与命中 P99 均更好。这里比较的是两套完整的订单存储和查找方式，单独更换内存池的收益还需同一套 v2 结构做对照。

全市场逐笔差分和四次全簿检查通过。仅订阅 AAPL、MSFT 的差分同样通过，建立 2 本簿并执行 163,825 次更新。基准的 BBO 校验和在两个版本间一致，AAPL 为 `15572754136604755760`，全市场为 `8478072678111006775`。
