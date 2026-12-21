# Lab04 — Scalable Counter Benchmark

本实验结合 CIA Ch6 与 OSTEP Ch29，研究全局共享状态、分片、False Sharing、批量合并以及读写竞争对并发计数器的影响。

## 1. 实现与语义

| 编号 | 实现 | Update | `get()` | `get_exact()` |
|---|---|---|---|---|
| C1 | Global Mutex | 全局 Mutex 内递增 | 全局值 | 同 get |
| C2 | Global Atomic | relaxed fetch_add | relaxed load | 同 get |
| C3 | Sharded | 每分片 Mutex 内递增 | 逐分片加锁求和 | 同时持有所有分片锁 |
| C4 | Padded Sharded | 同 C3，64 字节对齐分片 | 同 C3 | 同 C3 |
| C5 | Approximate | 本地 Mutex，达到 T 时合并到全局 Mutex | 已提交全局计数 | 全部分片锁再加全局锁，读取含余数总量 |
| C6 | Padded Approximate | 同 C5，64 字节对齐分片 | 同 C5 | 同 C5 |

工作线程使用固定下标，所有更新仅做 +1。C3/C4 的 `get()` 逐分片求和，`get_exact()` 在同时持有全部分片锁时读取一致状态。C5/C6 的 `get()` 只读取已提交的全局计数，精确读取包含局部余数且不会触发提交。合法下标、正 threshold 和总计数不回绕是实验前提。

### 正确性验证

Release 构建的 48 项测试全部通过，覆盖初始状态、单线程更新、不同分片、同一分片竞争、并发读取、threshold 边界与对齐。B1–B6 的实际更新数量和静止状态计数也通过校验。测试详见 [counter_test.cpp](counter_test.cpp) 和 [correctness.log](data/correctness.log)。

## 2. 环境与测量方法

- Intel Core i9-14900HX，8 P-Core、16 E-Core、24 物理核、32 逻辑 CPU，64 B Cache Line。Arch Linux，内核 6.18.64-1-lts，GCC 16.2.1，glibc 2.44，C++20，Release `-O3 -DNDEBUG`。
- 利用 `lscpu`、PMU CPU 列表获取拓扑。P-Core 主线程为 0、2、4、6、8、10、12、14，E-Core 为 16–31，随后增加 P-Core 的 SMT sibling（1、3、5、7、9、11、13、15）。每个 Worker 调用 `pthread_setaffinity_np` 并核验实际 mask。
- 每个性能配置使用 1,048,699 次 update/Worker，预实验使用 262,267 次。单 Worker 工作量固定，总工作量随 Worker 数增长，最大 threshold=4096 时每个分片仍完成 256 次提交。每配置预热 1 次，正式重复 5 次，每轮以固定随机种子打乱配置顺序，串行执行。
- `std::barrier` completion 记录 steady_clock 起止时间。线程创建、绑核、join 和计数验证在计时区间外。吞吐量为总更新数/经过时间，aggregate ns/op 为聚合吞吐量的倒数，即总墙钟时间（ns）/总更新数，不能据此推算单次 update 的实际延迟。Speedup 为同 Counter、同 threshold 的吞吐量与单 Worker 吞吐量之比，Efficiency 为 Speedup / Worker 数。
- B6 使用相同 Updater 布局和独立 P-Core 上的 Reader，读间隔为 1 ms、100 µs、10 µs 或连续读取。Reader 单独记录每次读的完成时刻和耗时，按最后一个 Updater 的结束时间排除越界读取。实际频率由计时内完成读数计算，读延迟包含时钟采样开销。采样保存也会影响 Reader 的竞争行为。

| 阶段 | 实验配置 |
|---|---|
| B1 | C1–C6 × 1/2/4/8/16/24/32 Worker，T=64（42） |
| B2 | 复用 B1 双 P-Core，新增同逻辑 CPU、SMT、8 Worker/4 P-Core（18） |
| B3 | C5/C6 × 1/2/8/24/32 × T=1/2/8/64/256/1024/4096（70，其中 10 已在 B1） |
| B4 | 1/4/16 Worker × 7 thresholds × 2 分布 × 2 更新规模，各 24 对随机样本，额外 1 对零值 |
| B5 | 复用 B1–B3，另测 4 个双 P-Core perf 配置 |
| B6 | C1–C6 × 2/4 Updater × get/exact × 4 读取频率（96），复用 B1 update-only |

共 216 个独立性能配置，216 条预热、1,080 条正式记录。B4 有 4,034 条准确性记录（含 2 条零值），perf 有 4 条预热及 20 条正式记录。正式运行脚本总耗时约 311 秒，所有计数验证通过，无超时或失败。完整环境和编译命令见 [environment.txt](data/environment.txt)，配置见 [matrix.json](data/matrix.json)。

## 3. B1 — Concurrent Update Performance

中位吞吐量，M updates/s。

| Counter | 1 | 2 | 4 | 8 | 16 | 24 | 32 |
|---|---:|---:|---:|---:|---:|---:|---:|
| C1 | 82.53 | 22.18 | 21.07 | 20.66 | 10.15 | 11.94 | 12.13 |
| C2 | 243.22 | 126.62 | 106.45 | 120.02 | 78.65 | 78.85 | 66.55 |
| C3 | 85.89 | 196.09 | 53.22 | 96.24 | 112.09 | 137.22 | 171.83 |
| C4 | 91.10 | 181.87 | 364.54 | 611.57 | 884.40 | 1289.77 | 1289.01 |
| C5 | 90.15 | 65.63 | 54.38 | 97.46 | 69.74 | 95.49 | 125.01 |
| C6 | 91.43 | 170.20 | 361.65 | 586.45 | 434.67 | 385.34 | 369.03 |

![Update throughput](figures/scalability.svg)
![Speedup](figures/speedup.svg)

- 单 Worker 时 C2 的中位吞吐量最高（243.22 M updates/s），双 Worker 时 C3 最高（196.09 M updates/s）。默认 T=64 的 B1 实验中，C4 在 4、8、16、24、32 Worker 的各组中均排名第一。
- C1 和 C2 的多线程扩展性受全局共享状态限制。`memory_order_relaxed` 放宽了内存序约束，原子 RMW 仍需取得缓存行写权限。Lock-free 的进展保证与 contention-free、scalable 是不同性质。分片和隔离缓存行在本实验中带来的扩展性收益表明，减少共享写入可能比单纯更换同步原语更有效。
- C4 在 2、4、8、24、32 Worker 时的 Speedup 分别约为 2.00×、4.00×、6.71×、14.16×、14.15×。24 Worker 达到 1289.77 M updates/s，加入 SMT 后基本持平。C6 在 T=64 时于 8 Worker 达到约 586.45 M updates/s，此后下降。
- 16/24 Worker 引入 E-Core，32 Worker 再引入 SMT。扩展性曲线也受到异构核心性能与执行资源共享的影响。C2 与 C3 的同步原语和分片策略均不同，C1 与 C3 的 Mutex 分片对照更直接。

## 4. B2 — CPU Topology

![Two-worker topology](figures/cpu_topology.svg)

两个 Worker 同逻辑 CPU/SMT/独立 P-Core 的 C1 中位吞吐量依次为 88.65/31.64/22.18 M updates/s，C2 为 273.67/168.91/126.62 M updates/s。两个独立 P-Core 上 C4 为 181.87 M updates/s，同逻辑 CPU 为 89.95 M updates/s。8 Worker/4 P-Core 的超额订阅组中，C4 的约 323.2 M updates/s 低于 8 个独立 P-Core 的 611.57 M updates/s。

这些布局对应不同的竞争机制。

- 同一逻辑 CPU 上的两个线程交替执行，可能减少同时访问共享状态的机会，但也受调度和抢占影响。
- SMT sibling 共享同一物理核心的缓存和部分执行资源，可在并行执行时产生资源竞争。
- 独立物理核心上的共享写入可能引发跨核缓存行写权限转移，分片布局则有机会减少此类竞争并利用多核并行。

SMT 的执行资源竞争和跨物理核心缓存行写权限转移需要分别分析。上述机制可以解释部分观测趋势，本实验尚未分别量化它们与操作系统调度的贡献。

## 5. B3 — Threshold Sweep

![Threshold throughput](figures/threshold_throughput.svg)

T=1 时，每次更新同时涉及局部锁和全局锁，批量提交失去意义，32 Worker 的 C6 中位吞吐量仅为 7.48 M updates/s。大规模更新下理论平均全局提交频率约为 `1/T`，增大 threshold 可以摊薄全局同步成本。理论提交数及频率按各分片更新次数计算，计时热路径无提交统计。

32 Worker 的 C6 实测吞吐量如下，单位为 M updates/s。

| Threshold | Min | Median | Max |
|---:|---:|---:|---:|
| 64 | 333.14 | 369.03 | 412.49 |
| 256 | 1135.94 | 1269.71 | 1343.31 |
| 1024 | 1171.70 | 1341.48 | 1405.19 |
| 4096 | 1219.44 | 1285.95 | 1394.93 |

T 从 64 提高到 256 时吞吐量明显提升，256–4096 区间开始出现收益饱和。后三组有效样本的 Min–Max 范围重叠，当前数据不足以确定最优 threshold，也无法独立解释 T=4096 中位数的下降。32 Worker 的 C5 在 T=64 到 4096 间约为 117–130 M updates/s，明显低于 C6。局部分片的布局相关竞争仍可能限制未对齐版本的扩展性。

## 6. B4 — Randomized Accuracy

![Randomized accuracy](figures/accuracy.svg)

随机种子 20261221。工作规模参数为每分片 512 或 8192。均匀组在其附近随机抽样，不均匀组将大部分更新集中在一个随机分片，其余分片采用较小的随机配额。单 Worker 无法形成跨分片不均匀。除 T=1 外，若所有配额都是 T 的整数倍则增加第一分片一次更新。C5 与 C6 对同一配额分别执行实际并发更新，并在全部线程退出后读取近似值及精确值。

在无并发更新、分片下标合法、`T > 0` 且计数不溢出的前提下，N 个分片的误差可由局部余数精确计算。

```text
exact = sum(updates)
global = sum(floor(updates[i] / T) * T)
error = exact - global = sum(updates[i] % T)
0 <= error <= N * (T - 1)
```

若各分片余数近似服从 `0` 到 `T-1` 的均匀分布，期望误差约为 `N * (T - 1) / 2`。该期望依赖分布假设。全部 4,034 条记录通过公式验证，两种实现的配对数值相同，Padding 不改变逻辑计数结果。零计数的相对误差留空。

16 Worker、均匀分布、规模 8192 时，T=64 的平均绝对误差约 497.58，P95 为 614，平均相对误差为 0.38%。T=4096 的平均绝对误差为 32227.67，P95 为 39290，平均相对误差为 24.50%。24 个样本的 P95 使用 nearest-rank 计算，完整分布见 [accuracy_raw.csv](data/accuracy_raw.csv)，各组统计见 [accuracy_summary.csv](data/accuracy_summary.csv)。

- 增大 threshold 通常增大平均误差及理论上界，单个工作负载的实际余数可能非单调变化。
- 当所有分片的累计更新数均小于 threshold 且精确总数为正时，全局计数仍为零，相对误差为 100%。本实验 16 Worker、均匀分布、规模 512、T=4096 的所有样本都处于这种情况。
- 非均匀负载可能因热点分片频繁提交而具有较低相对误差。例如相同的规模 512、T=4096 下，非均匀组的平均相对误差约为 50.32%。这一优势取决于实际更新配额。

## 7. B5 — False Sharing

![Padding speedup](figures/false_sharing.svg)

GCC 的实际 class layout 显示 C3/C5 的 slot 为 48 B、对齐 8 B，C4/C6 的 slot 为 64 B、对齐 64 B（[layout.txt](data/layout.txt)）。T=64 时，C4/C3 的 Padding Speedup 在 SMT 为 0.95×，两个 P-Core 为 0.93×，4 个 P-Core 为 6.85×，8 个 P-Core 为 6.35×，24 个物理核心为 9.40×。C6/C5 在相同布局分别为 1.04×、2.59×、6.65×、6.02×、4.04×。

C4/C3 在双线程布局下无明显收益，从四个 Worker 的独立 P-Core 布局开始出现明显提升。实际对象地址、Mutex 的活跃字段、缓存行边界及参与更新的分片数，都可能影响哪些字段共享缓存行。本实验缺少运行时热点字段的缓存行地址，双线程现象的具体原因仍未确定。Padding 对吞吐量的影响得到同条件对照支持，其具体缓存一致性成本尚未直接量化。C5/C6 的 Padding 还可能改变全局状态与第一分片的缓存行关系，这是潜在的布局混杂因素。

双 P-Core 四个配置的 perf 每组中位数（用户态，计数区间覆盖整个进程）：

| Counter | Cycles/update | Instructions/update | IPC | Cache references/update | Cache misses/update |
|---|---:|---:|---:|---:|---:|
| C3 | 52.82 | 79.32 | 1.50 | 0.01255 | 0.00081 |
| C4 | 52.89 | 78.32 | 1.48 | 0.01279 | 0.00040 |
| C5 | 150.82 | 86.44 | 0.57 | 0.39251 | 0.00398 |
| C6 | 54.91 | 85.43 | 1.56 | 0.02972 | 0.00587 |

计数器运行比例为 100%。`perf_event_paranoid=2` 下内核态探测失败，完整 context-switches 和 cpu-migrations 留空，用户态筛选结果另存。未采集 perf c2c。普通 Cache Misses 无法直接证明 False Sharing，C5/C6 的周期和 IPC 差异与上述布局影响假设相容。

## 8. B6 — Read/Write Trade-off

![Read trade-off](figures/read_tradeoff.svg)
![Read latency](figures/read_latency.svg)

4 Updater、连续 Reader 下，C3 的 get/exact 更新吞吐量分别为 update-only 的 79.2%/38.7%，C4 为 71.1%/6.5%，C5 为 92.3%/27.1%，C6 为 70.0%/4.7%。C1 读取与更新争用全局锁，C2 读取是 relaxed load。C3–C6 的 `get_exact()` 按固定顺序逐步获取全部分片锁，等待后续锁时仍持有前面的锁，因此持续精确读取可能形成跨分片竞争，削弱分片的吞吐量收益。C5/C6 的近似 `get()` 只获取全局锁，避免访问每个局部分片。

以 4 Updater、连续 Reader 的 C5/C6 为例，读取频率及单轮平均读取耗时的中位数如下。

| Counter | Interface | M reads/s | Mean read ns（Median） |
|---|---|---:|---:|
| C5 | get | 17.91 | 34.30 |
| C5 | get_exact | 2.81 | 333.52 |
| C6 | get | 10.03 | 76.01 |
| C6 | get_exact | 2.57 | 365.59 |

近似读取和精确读取具有不同的精度语义。读取耗时、实际读取频率与更新吞吐量损失应结合解释。

**C3/C4 的 `get()` 语义**。逐分片加锁读取无法保证各分片数值来自同一时刻的一致状态快照。不过，在当前仅支持 +1、没有 decrement 或 reset 且不会溢出的前提下，各分片计数单调递增，读取的和必然位于调用起止时的真实总数之间。真实总数每次只增加 1，因而在调用区间内的某一时刻必然等于返回的标量总数。在这一特殊模型下，标量总数具有精确语义。`get_exact()` 则在同时持有全部分片锁时读取一致状态。上述标量结论依赖单位递增的前提，不能直接推广到 decrement、reset 或任意增量。

## 9. 实验限制

- 正式计时范围约为 3.64 ms–4.76 s，1,080 次正式测量中有 368 次短于 20 ms。216 个配置的吞吐量 CV（样本标准差/均值）的中位数约为 10.3%，其中 16 个配置超过 20%。五次重复适合本学习实验，几个百分点的微小差异仍难以确认。全部有效样本保留。
- 系统保持原 powersave governor。CPU 动态频率、后台任务、异构核心、Mutex 实现及调度均可能影响结果。每个 Worker 工作量相同，Speedup 反映聚合吞吐量的扩展。
- B6 高读取频率组的目标间隔为 10 µs，理论频率为 100k reads/s，实际各配置的读取频率中位数约为 31k–33k reads/s。`sleep_until` 的唤醒与调度精度会影响实际频率。Continuous Reader 比较的是各接口持续读取产生的竞争，请求速率由实际读取成本决定。
- 部分低频读取组每次仅取得十余个样本。读取耗时包含时钟采样开销，Reader 的采样保存和 vector 扩容也可能影响并发竞争与实际读频率。
- perf 的采样范围受硬件和权限限制，尚未直接测量完整的缓存行迁移事件。普通 Cache Misses 及有限重复无法确定具体的一致性成本或证明所有线程调度下的正确性。

## 10. 实验总结

1. 全局共享写入的竞争限制了 Mutex 和 relaxed Atomic Counter 的多核扩展性，分片可以减少共享状态的访问。
2. 分片间的 Cache Line 隔离具有显著的多核性能收益，收益随实际拓扑、分片数和布局变化。
3. Approximate Counter 通过 threshold 控制全局提交频率，提高吞吐量的同时扩大误差上界。实际误差还依赖各分片的工作量和余数。
4. 读取语义与读写比例会改变计数器的性能。持续精确读取可能破坏纯更新场景下的分片扩展性。
5. 性能排名需要结合具体拓扑、工作负载、有效样本波动和计量范围解释，本实验对照展示了机制相关的性能现象，具体微架构开销仍需独立证据。

## 11. 完整复现

从仓库根目录执行（需 g++、CMake、Ninja、Python 3、perf、taskset、timeout，绘图需 Matplotlib/NumPy）。运行器要求实际 8P+16E 且可绑定的 32 个 CPU 拓扑与本轮相符。

```bash
cmake -S lab04 -B build/lab04-benchmark/release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/lab04-benchmark/release
ctest --test-dir build/lab04-benchmark/release --output-on-failure
# 单次更新：模式 Counter Threshold 每线程更新数 读取接口 间隔 ReaderCPU UpdaterCPU...
build/lab04-benchmark/release/counter_bench update C6 64 1048699 - 0 - 0 2
# 完整实验使用新的空目录
python3 lab04/script/run_benchmark.py --output build/lab04-benchmark/reproduction
python3 lab04/script/plot_results.py --data build/lab04-benchmark/reproduction --figures build/lab04-benchmark/figures
# 重绘已归档资料
python3 lab04/script/plot_results.py
```

正式原始 CSV、预热、随机配额、perf 输出和汇总均在 [data/](data/)。绘图脚本复算数据公式和分组后生成 SVG。[raw.csv](data/raw.csv) 保存全部正式性能样本，[warmups.csv](data/warmups.csv) 保存预热。[summary.csv](data/summary.csv) 包含每组中位数、均值、标准差、最小值、最大值、P95、CV、Speedup 和 Efficiency。[padding_summary.csv](data/padding_summary.csv)、[accuracy_summary.csv](data/accuracy_summary.csv)、[perf_raw.csv](data/perf_raw.csv) 与 [perf_summary.csv](data/perf_summary.csv) 分别用于布局、准确性及 perf 分析。
