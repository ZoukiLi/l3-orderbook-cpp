# 从一个基准到一条能解释的 perf 证据

练习用同一份 BX 全日文件比较两本簿。先回答“哪个更快”，再用 perf 回答“进程把 CPU 时间花在哪些地方”。项目内的单笔延迟和整段吞吐都有明确边界；perf 从进程启动数到退出，覆盖范围更大。

## 1. 先把两次运行变成同一个问题

在 Linux 仓库根目录设置变量。构建过程和实验结果见 [v3 对照](V3_RESULTS.md)。选择本机允许的 CPU；本次 WSL 用 10。

~~~bash
data=../.local/market-data/20191230.BX_ITCH_50
build=build/ob-common
out=order_book/benchmarks/results/2026-12-02
cpu=10
w=$(cat "$out/width.txt")
taskset -pc $$
lscpu -C
taskset -c "$cpu" "$build/common_replay" "$data" v2 1024 bbo all
taskset -c "$cpu" "$build/common_replay" "$data" linked "$w" bbo all
~~~

先看帧数、有效更新数和 BBO 校验和是否相同，再看时间。单次运行输出的第一列是回放秒数；实验脚本生成的 CSV 有列名。正确性专场另含活单校验和、盘中分档及 FIFO 校验和。正式选择窗口用不同进程、打乱版本顺序的多轮中位数，避免某个版本总在机器最空闲时运行。此时不用开采样器。

## 2. perf stat，先看能测什么

~~~bash
perf version
perf list cache
perf stat -e cycles:u,instructions:u,cache-misses:u -- true
taskset -c "$cpu" perf stat -r 3 \
    -e task-clock,context-switches,cpu-migrations,page-faults \
    -- "$build/common_replay" "$data" linked "$w" bbo all
~~~

- 看硬件事件是否有数值。显示 `<not supported>` 时按缺失记录。它和数值零有不同含义。
- 看 time elapsed、task-clock、context-switches 与 cpu-migrations。第一项是墙钟时间，第二项是进程实际拿到 CPU 的时间。若墙钟变长而 task-clock 接近，先看调度。固定一个 CPU 应使迁移很少。
- page-faults 包含映射文件的轻微缺页。驱动会预触整份输入，整进程数据显示的缺页不能直接归给订单节点。
- 在有硬件 PMU 的真机上，分别添加 `cycles:u,instructions:u` 和本机支持的缓存事件（例如 `L1-dcache-load-misses:u,LLC-load-misses:u`）。对同样数量的更新比较 cycles/update 和 misses/千次更新；先用 `perf list --details` 查事件定义。一次放太多事件会导致复用计数器，看计数输出末尾的覆盖百分比，必要时分次采集。窗口覆盖率只描述价格落点，无法换算成 CPU cache 命中率。

## 3. perf record，找值得读的函数

~~~bash
mkdir -p "$build/perf"
taskset -c "$cpu" perf record -e cpu-clock:u -F 997 --call-graph fp \
    -o "$build/perf/linked.data" -- "$build/common_replay" "$data" linked "$w" bbo all
perf report -i "$build/perf/linked.data" --stdio --no-children -g none --percent-limit 1
perf report -i "$build/perf/linked.data" --stdio --children -g none --percent-limit 3
~~~

构建使用 `-O3 -g -fno-omit-frame-pointer`，保留优化、符号和帧指针。这里用用户态 CPU 时钟按约 997 Hz 采样。先读第一张表的 **Self**，它统计采样时指令指针实际落在哪个符号。第二张表的 **Children** 将子调用也计入父函数。沿调用链找出簿更新、分配器或解析器的成本。优化编译会把小函数内联进上层的大符号。想看它具体落在哪段代码，可以打开：

~~~bash
perf report -i "$build/perf/linked.data"
# 在目标符号上按 a 进入 annotate；q 返回。
~~~

对照两版时，耗时与热点比例一起读。例如某函数从 10% 变成 15%，但整个进程的 CPU 时间减半，这个函数的绝对耗时仍可能下降。几十个样本的差别尤其容易受噪声影响。CPU 时钟样本能定位耗时路径，缓存缺失造成的停顿需由本机硬件事件再验证。

## 4. 留证据和复跑

**这次实测我是这样读的。** [硬件探测原文](perf/pmu-probe.txt)里三项都显示 `<not supported>`，所以我把缓存原因留给裸机复核。先看 [v2 的 stat](perf/v2-stat.txt)，三轮进程 task-clock 平均约 10.71 秒，墙钟约 17.91 秒；这一层含预触行情和进程退出，WSL 返回的计数带 `:u`。再分别看两份采样：

| 从哪里读 | 实际看到什么 | 对下一步的作用 |
|---|---|---|
| [v2 Self](perf/v2-self.txt) | 7,084 个样本中 1,352 个落在价档树 `try_emplace`，占 19.09% | 树的查找/插入值得调查。这个函数在键已存在时也会运行，需要分开数“已有档”和“新建档”，才能量到分配频率。 |
| [64 档双链 Self](perf/linked-self.txt) | `OrderBook::best()` 为 20.02%，`remove` 为 12.63%，`lookup` 为 12.05% | 改完价格索引后，热点变了。全日要逐笔读双侧 BBO；下一组可测缓存最优档的位置、只在该档撤空或有更优价时更新。 |

代码里的 `best()` 会检查窗口位图并和溢出树比较。20.02% 是整段程序中落到该函数的 CPU-clock 样本占比。它不能拆出位扫描、比较价格、指针加载或等待内存各用了多少时间。要验证新思路，应固定窗口和 FIFO，只改这一项，再重复步骤 1 至 3。

我还对这个函数运行了下面这条命令。它把 1,933 个函数内样本映射到源码和汇编；例如 `314b8` 附近落了该函数样本权重的 22.19%，`314e2` 附近为 13.55%。两处都在取近档、检查溢出及比较报价的路径上。采样中断可能偏离实际产生等待的指令，这些局部百分比不能当作某一条指令本身的执行延迟。[annotate 原文](perf/linked-best-annotate.txt)

~~~bash
perf annotate --stdio -i "$build/perf/linked.data" \
    -s 'itch::book::v3::OrderBook<itch::book::v3::Intrusive>::best() const'
~~~

~~~bash
bash order_book/benchmarks/scripts/profile_books.sh "$data" "$build" "$out/perf" "$cpu" "$w" v2 linked linked-4096 small4 deque links itch5
~~~

这会收集环境、硬件探测、每版三次 stat、记录命令的输出、采样数和两种 report 文本。体积较大的 perf.data 留在本机构建目录。打开实测的 [perf 输出目录](perf/) 和 [逐轮原始 CSV](runs.csv)，可以将解释追溯到测量。换真机时给输出选择一个新目录，以便保留本轮结果。

[perf stat 手册](https://man7.org/linux/man-pages/man1/perf-stat.1.html) · [perf record 手册](https://man7.org/linux/man-pages/man1/perf-record.1.html) · [perf report 手册](https://man7.org/linux/man-pages/man1/perf-report.1.html)
