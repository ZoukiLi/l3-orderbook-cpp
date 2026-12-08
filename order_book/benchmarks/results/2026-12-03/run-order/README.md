# 同一个 v3 的运行顺序对照

在 WSL2 内从 `llcpp-lab` 仓库根目录运行。复用安装好的 Clang 20、Abseil、2019-12-30 Nasdaq BX 全日文件和此前对比的上游检出。最后一个位置参数是 CSV 输出路径，复测时另选文件名即可保留本次记录。

```bash
python3 order_book/benchmarks/results/2026-12-03/run-order/replay_order.py \
  ../.local/market-data/20191230.BX_ITCH_50 \
  third_party/itch5-orderbook \
  build/ob-common/run-order/repeat.csv --cpu 10
```

脚本编译一个诊断二进制，先验证全日摘要和五个 L3 检查点，再从新进程运行同一个 `linked 1024 apply all`。每组三场，第一场统一跑一遍 v3，随后两场对调是否在上一进程退出后额外等 12 秒。四组的等待顺序为 0/12、12/0、12/0、0/12。每场都在文件映射预触结束后计时，只测解析及改簿。0 秒表示没有额外 sleep，上一进程收尾和下一进程启动、预触仍然花时间。

[observation.csv](observation.csv) 记录每场墙钟秒数、计时段的 UTC 微秒时间戳、WSL 线程 CPU 纳秒数、主要和次要缺页、自愿和非自愿上下文切换，以及帧、更新和订单簿数量。可用本组 `immediate` 减去 `rest` 的墙钟秒数检查方向和差值。原来四组 v3 与 itch5 的时间见 [production-pairs.csv](../apply/production-pairs.csv)。

[host-total.csv](host-total.csv) 是后半段 Windows 宿主机每秒采样，时间戳为 UTC 毫秒。两列分别来自 `Processor Information(_Total)\% Processor Performance` 和 `% Processor Time`。对齐计时段时只取整个采样区间在段内的行。这两个指标聚合了全机逻辑处理器，无法给出订单簿线程所用物理核的忙时频率。
