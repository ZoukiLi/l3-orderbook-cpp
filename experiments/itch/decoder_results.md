# ITCH 输入、SIMD 和分支提示实验

## 输入边界

输入已经在内存里，`FrameCursor` 借用原缓冲区，用两字节大端长度划出一条消息体。调用 `on_frame` 时传消息体的首地址和长度。筛掉其他定位号和不改簿的类型后，在 SPSC 队列预留的槽位里直接填写主机字节序字段。未向队列保留历史文件的指针，调用返回即可复用接收缓冲区。

覆盖 A/F 新单、E/C 成交、X 撤量、D 删除、U 替单。C 的成交价、可打印标志和 E/C 的成交编号均解码。F 的做市商标识与这些 L1/L2/L3 状态无关，输入层跳过。程序把 R 的股票代码映射成当天的定位号。交易所协议定义可查 [TotalView-ITCH 5.0](https://www.nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHSpecification.pdf)。

## 可重复的输入

在工作区根目录的 WSL shell 里运行下面的命令。真实文件保存在工作区的 `.local/market-data/nasdaq-itch-20190130`，属于 2019-01-30 的盘前样本。原来的 4,000,000 **压缩字节**前缀提取为 7,361 字节、230 帧，其中 170 条更新订单簿。这里的两个长度表示压缩档案的输入范围及过滤 AAPL 后的解压输出。

```sh
src=llcpp-lab/experiments/itch
data=.local/market-data/nasdaq-itch-20190130
python3 "$src/workload.py" generate "$data/AAPL-synthetic-120000.itch" \
    --events 120000 --live 2048 --seed 7 --other-every 5
curl -fL --range 0-16777215 --max-filesize 16777216 \
    'https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/01302019.NASDAQ_ITCH50.gz' \
    -o /tmp/nasdaq-20190130.first16MiB.gz.part
python3 "$src/workload.py" extract "$data/AAPL-first-16777216-gzip-bytes.itch" \
    /tmp/nasdaq-20190130.first16MiB.gz.part
python3 "$src/workload.py" extract "$data/all-first-16777216-gzip-bytes.itch" \
    /tmp/nasdaq-20190130.first16MiB.gz.part --all-symbols
```

16 MiB 压缩前缀 SHA-256 为 `fed811b6e4ec65a92dc3cc83e0a128bc090f4368715a0a10e7e91189a289ebbe`，尾部 10 字节不够组成完整消息。保留下来的全市场文件有 41,684,044 字节、1,437,632 帧，时间范围 03:03:59.687760787–04:57:05.759441126（纽约当地时间，涵盖开市准备与盘前行情）。其 SHA-256 为 `85f8d54e59d9c5f2a2c10611378539d27be51ba50a825b76f7e98f65024507e4`。

AAPL 文件有 27,892 字节、844 帧，其中 A 410、D 163、E 199、X 2，共 774 条更新；另有 R、H、Y 各 1 条，L 50 条与 P 17 条。该文件时间范围 03:08:34.236639255–04:56:13.705210759，SHA-256 为 `dfdf8e1c581b5ab7c9f9db0dd9928a6174ec0a6f321f002081e14ef81293289f`。其前 7,361 字节与原有小片段的 SHA-256 完全一致。两个文件来自相同交易时段，按定位号 14 回放接收相同的 774 个簿事件。

合成数据用于改变工作集与分支分布，不能据此推断交易所真实开盘流量。120,000 条目标股更新，另有 48,000 条异标的更新和两条目录消息。峰值 2,048 笔挂单，价格分布集中在最优档附近并保留远端，A/F/E/C/X/D/U 均有覆盖。默认测试生成 SHA-256 为 `5eff9b859baed6b94812d6562b76f65fe006736a433d112f4388880a641a3877`，生成脚本会写出各类条数与哈希。

## 只改变解码器时怎样测

```sh
g++-14 -std=c++20 -O3 -g -march=native "$src/decoder_probe.cpp" -o /tmp/itch-decoder-probe
taskset -c 8 /tmp/itch-decoder-probe "$data/AAPL-synthetic-120000.itch" AAPL 9 1200000
taskset -c 8 /tmp/itch-decoder-probe "$data/AAPL-first-4000000-gzip-bytes.itch" AAPL 9 1200000
taskset -c 8 /tmp/itch-decoder-probe "$data/AAPL-first-16777216-gzip-bytes.itch" AAPL 9 1200000
taskset -c 8 /tmp/itch-decoder-probe "$data/all-first-16777216-gzip-bytes.itch" AAPL 9 1200000
objdump -dC -Mintel /tmp/itch-decoder-probe > /tmp/itch-decoder-probe.asm
grep -E 'movbe |vpshufb|vpsrldq' /tmp/itch-decoder-probe.asm | head -40
```

Intel Core Ultra 5 125H，Ubuntu WSL2 6.6.87.2，GCC 14.2.0，在逻辑 CPU 8 上运行。预装载文件、预热一轮，随后九轮各以确定性打乱的顺序运行四种组合。每次读取至少 1,200,000 帧，计入划帧、筛股票、解码、更新所有业务字段的校验和，不包括磁盘、订单簿和发布。每种组合校验帧数、选中事件数、校验和；逐字段一致性另由功能测试检查。

下表为**九个试次的每输入帧平均用时，再取中位数**，单位为 ns/frame。它回答的是热回放的解码吞吐成本，不代表单条行情的 p50 延迟。小样本会反复命中特别小的代码和数据工作集。

| 输入 | 标量 | 标量 + 提示 | 手写 shuffle | shuffle + 提示 |
|---|---:|---:|---:|---:|
| 真实小片段，230 帧 | 3.17 | 3.20 | 3.21 | 3.23 |
| 真实 AAPL 预筛选，844 帧 | 3.56 | 3.51 | 3.51 | 3.79 |
| 相同时段全市场，1,437,632 帧，目标 AAPL | 3.89 | 4.57 | 6.22 | 4.86 |
| 合成混合流，168,002 帧 | 8.79 | 8.34 | 8.49 | 8.67 |

逐次原始值在同目录的 `decoder_sample.csv`、`decoder_aapl16.csv`、`decoder_all16.csv` 与 `decoder_synthetic.csv`。合成流上四种结果的最小至最大范围分别为 8.12–9.76、7.89–9.55、8.10–9.39、8.13–10.50 ns/frame。全市场数据只有约 0.054% 输入触发字段解码，四组试次范围分别为 3.09–6.52、3.20–8.18、3.24–7.87、3.00–7.48 ns/frame，明显重叠。这组宽幅波动覆盖了读 41.7 MB 输入的成本，把差异完全归因于 SIMD 指令或分支预测缺乏证据。

## 真正生成了哪些指令

- 标量 C 成交分支中，反汇编能看到 `movbe r11,QWORD PTR [r12+0xb]` 和 `movbe ebp,DWORD PTR [r12+0x13]`。固定宽度、允许未对齐的 `memcpy` 加字节反转在这里已经融合为大端整数载入。
- 手写 SSSE3 路径从同一帧读 16 字节，用 `vpshufb` 同时整理两个字段。订单号、数量最终要用于 ID 索引和整数计算；反汇编可见 `vmovq`、`vpsrldq`、`vmovd` 把结果取回通用寄存器。D 只有一个字段，沿用标量读取。X 最短仅 23 字节，从偏移 7 开始读 16 字节，最后一个字节正好在消息体内。
- 在基准程序的 U 替单分支，**写成标量的两个相邻 64 位字段也被 GCC 合并成了** `vmovdqu`、`vpshufb`、`vpsrldq`。对照组衡量工程中正常开启优化的 C++，不能假设只有手写组会使用 SIMD。
- 提示版把“其他股票”视作冷分支，把 A 视作热分支。该构建的提示版 A 入口是 `cmp al,0x41; jne ...`，顺序向下就执行 A 的 `movbe`。提示影响编译器布局；实际分支预测成败还依赖输入分布。上面的耗时与反汇编不足以推出错分支次数。

对这个负载，单条消息的散落字段少，标量版本已能生成有效指令，手写 SIMD 还需取回标量。不同消息类型占比、消费者是否使用某些字段、函数是否内联都会改变最终结果。保留四个可比较方案；实际订单簿是否选用 SIMD 或提示，以含状态更新和发布的端到端对照为准。
