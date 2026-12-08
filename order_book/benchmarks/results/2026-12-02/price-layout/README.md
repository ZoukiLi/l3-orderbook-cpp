# itch5 与 v3 的对照实验

使用 2019-12-30 Nasdaq BX 全市场行情、1,024 档和单线程绑核 10。计时从共同 parser 开始遍历已预触的行情文件，到处理完最后一帧。每次有效改簿都读取买一和卖一的价格与数量，计入相同摘要。每组单独启动进程。逐笔及五个完整深度摘要另跑 `verify`。

## 可独立复现的替换

五轮中位数如下。上游原版 5.214 秒，只换价档布局 6.463 秒，只换订单池 8.145 秒，两者同时换 9.339 秒，项目 v3 双链 8.534 秒。两个单项在五个同轮比较中均增加耗时。单换价档布局使进程峰值 RSS 下降约 219 MiB。上述单项测的是上游实现上的替换，不宜换算成优化 v3 能收回的秒数。

独立的四轮哈希表对照中，上游原表和 Abseil 的中位数分别为 8.302 和 8.824 秒，同轮互有两次领先。原表自身的全日耗时从 4.153 到 9.992 秒，因此该组无法稳定判定哪张表更快。[v3 同宽度 CPU 样本](v3-linked1024-self.txt)中，双侧 `best()` 占 Self 22.49%，`lookup` 占 12.72%，`remove` 占 12.26%。这是用户态 CPU 采样；WSL 此次没有可用的硬件缓存计数。所有实验版本的逐笔摘要和五次完整深度摘要均与基线一致。

每个补丁都相对 [itch5 固定提交 c3d4592](https://github.com/danielsezhang/itch5-orderbook/tree/c3d4592918c4ffb078d22df517c59e5c4ffea678)，仅用于单线程实验。分别应用到该提交的独立临时副本。

| 补丁 | 替换内容 |
|---|---|
| [levels-ptr.patch](levels-ptr.patch) | 窗口与溢出树存价档指针。价档首次挂入时从共享的单线程 PMR 取，清空时归还。订单、位图和重定位算法仍用上游实现。 |
| [orders-pmr.patch](orders-pmr.patch) | 固定大小的订单节点改由共享的单线程 PMR 分配和归还，价档保持内嵌。 |
| [both.patch](both.patch) | 同时改变上述两项，价档和订单共用该 PMR。 |
| [hash.patch](hash.patch) | 用系统 Abseil 的 `flat_hash_map<uint64_t, Order*>` 实现原索引接口，保留上游调用查找、插入和删除的次序。包含表初始容量、负载策略和查找算法的变化。 |

在 llcpp-lab 根目录中，设 `source_dir` 为相应临时副本的绝对路径，`data` 为原始行情文件路径。使用与上游基线相同的 Clang 20 优化选项。对于哈希表对照，编译时在 `-latomic` 前加入 `$(pkg-config --libs absl_flat_hash_map)`。

```sh
clang++-20 -O3 -g -DNDEBUG -fno-omit-frame-pointer -std=c++20 -mcx16 \
  -DCOMPARE_UPSTREAM -I "$source_dir/include" \
  order_book/benchmarks/common_replay.cpp "$source_dir/src/order_book.cpp" \
  "$source_dir/src/order_pool.cpp" -latomic -o /tmp/book-ablation
taskset -c 10 /tmp/book-ablation "$data" itch5 1024 verify all
taskset -c 10 /tmp/book-ablation "$data" itch5 1024 bbo all
```

[五轮原始数据](runs.csv)中的五组轮流占据每个执行位置。[索引对照](hash-runs.csv)单独做四轮，交换两组先后顺序。比较同轮耗时可以看到调度与频率波动。峰值 RSS 包含映射的原始行情文件。
