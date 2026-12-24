# Lab05 — Concurrent Data Structures Benchmark

B1–B7 对照 Stack、Linked Queue 和 Ring Queue 的操作成本、并发吞吐量、拓扑差异，以及延迟回收的时间与空间开销。正常性能版本直接调用生产头文件。独立生成的实验对照包括仅加 Padding 的 SPSC、不同回收阈值、回收追踪和 MPMC CAS 计数。

## 实验矩阵

| 组 | 配置数 | 主要变量 |
|---|---:|---|
| B1 | 52 | 纯入队/入栈、纯出队/出栈，1 或 4 Worker，主要为 8 B，附 64 B |
| B2 | 26 | 交替 Push/Pop，1、2、4 Worker，严格按实际支持范围 |
| B3 | 59 | 独立 Producer/Consumer，1P1C 至 8P8C，固定批次约束在途元素 |
| B4 | 110 | 批大小 1、8、64、256、1024，单线程突发与 1P1C 波次 |
| B5 | 51 | 基础 SPSC、仅 Padding、Cached Index，近似目标 16 KiB 至 64 MiB，8/64/256 B Payload，补充深队列 |
| B6 | 10 | RetiredTreiberStack、HazardQueue 的每次、2H、4H、8H 扫描以及直接释放对照 |
| B7 | 52 | 逐 Worker 绑核，单逻辑 CPU、同核 SMT、独立核、超额订阅、未绑核 |

全部 360 个吞吐量配置各一次预热、五次正式重复。B1/B2 主配置执行 131,072 个元素，B3 执行 65,536 个元素，B4/B7 主配置执行 32,768 个元素。B5 至少遍历一个完整物理环，B6 预填 131,072 个元素。完整参数以结果包中的 `cases.csv` 为准。

- TreiberStack、MichaelScottQueue 只在无并发删除的并发纯 Push、或在单线程操作中使用。多线程纯 Push 结束并 join 后才串行验证。
- SPSC 同时只允许一个 Producer 和一个 Consumer，单线程也可顺序执行。MPMC Ring 的失败表示目标槽位暂不可用。全部负载使用无异常的固定大小 Payload、正常容量以及离回绕边界很远的计数范围。
- 仅 Padding SPSC 由基础 SPSC 生成，对两个共享索引分别应用 64 字节对齐。Cached Index 版本来自生产 `CacheLineUpQueue`。
- H = 192，生产阈值 2H = 384。每次扫描变体的 Buffer 仍为 2H，其他变体分别为 4H 和 8H。生成器逐条校验源代码匹配。每个 Buffer 的可保护存活节点上限小于其容量，挑战每次扫描的是触发频率而非减少可用容量。

## 测量协议

Worker 完成初始化、逐线程 affinity 验证及局部缓冲区预分配后进入起跑屏障。起止屏障的 completion 使用 `steady_clock` 记录操作窗口。预填、线程创建与 join、精确 ID 校验、析构均在窗口外。每次 Push-only 串行 drain 用于验证元素，该阶段与最终析构独立计时。对延迟回收结构，伴随插桩运行区分计时区间遗留的退休节点和验证 drain 后遗留的退休节点。

成功的 Push/Pop 分别计一个操作。B2–B5/B7 混合负载的完整传输每件计两个操作，因此 ops/s 为 items/s 的两倍。纯操作的 items/s 表示完成的元素操作，`transferred_items` 为零。各线程使用固定成功配额，Pop 失败后重试，到达配额才退出。所有失败统一 `std::this_thread::yield()`。计时区间的计数和结果缓冲均为线程私有，join 后检查 ID 范围、唯一性、序列和最终状态。定量尾延迟测试中，Payload 校验、样本写入和调度会影响闭环负载。

B3/B5/B7 独立角色从空容器启动，每个波次最多当批指定的元素数，默认 1,024。B4 的 1P1C 每波恰好 B 项，使用阶段屏障等双方完成，阶段同步成本计入吞吐量。B4 单线程先连续 Push B 项，再 Pop B 项。B5 小波次改变的是物理槽位地址的复访周期，逻辑在途深度受波次约束。补充的深度实验使用纯串行突发填充半个环，记录实际工作集 `capacity × sizeof(Slot)`。

延迟在独立运行中记录成功调用、失败调用和从构造 Payload 或首次 Pop 尝试开始到最终成功的耗时。成功样本全部记录，失败样本每个 Worker 使用最多 8,192 条的蓄水池。每次调用的计时值不扣除时钟读取开销。使用合并后整数纳秒样本的 nearest-rank 分位数，均值由实际样本加权。失败样本池的上限使各 Worker 的失败分布权重受采样规模影响。P99.9、P99.99 和 Max 对样本量、调度和探针扰动敏感。

B6 的正式吞吐量取自无插桩二进制，路径延迟、节点滞留与回收数据取自独立运行。单 Pop Worker 下可逐项记录活跃元素数与退休节点数，并在退出后观察 Buffer 遗留。峰值包括扫描前临时达到的 Buffer 长度，平均值按每次 Pop 完成后的长度计算。早期快路径的阻塞来自操作本身和调度，Scan 样本按实际是否执行 Scan 分类。退休节点字节数按节点对象大小计算，独立记录固定 Buffer 元数据。glibc 的 `mallinfo2` 采样仅描述测试进程在析构前后的堆 arena 和可用块，包含其他 C++ 分配和线程缓存影响。节点滞留、allocator 留存与 RSS 是不同指标。

B7 的线程级切换次数来自 Worker 的 `getrusage(RUSAGE_THREAD)`，范围覆盖起止屏障附近。独立的 MPMC CAS 计数变体记录票号 CAS 的尝试和失败量，并校验 CAS 尝试数等于成功操作数加 CAS 失败数。失败 API 调用与 CAS 失败分别统计，CAS 变体耗时未用于正式比较。

## 环境与数据验收

| 项目 | 正式测量环境 |
|---|---|
| CPU | Core i9-14900HX，8 P-Core、16 E-Core、32 逻辑 CPU，单 NUMA Node |
| 拓扑 | P-Core 的 SMT 对为 0/1 至 14/15，E-Core 为 16–31，允许 CPU 0–31 |
| 软件 | Arch Linux x86-64，Linux 6.18.64-1-lts，glibc 2.44，GCC 16.2.1，CMake 4.5.1，Ninja，perf 7.3.4-1 |
| 构建 | Release，`-O3 -DNDEBUG -std=gnu++20 -Wall -Wextra -Wpedantic` |
| 数据版本 | 生产源码基于 `d62bb93`，测量时 Benchmark 工作树和生成的对照版本另有源文件及二进制哈希记录 |

- 吞吐量 360 个配置、360 次预热、1,800 次正式测量全部成功。用固定种子打乱配置次序，再按轮次交错执行。窗口中位数为 4.171 ms，有 995 次短于 5 ms。短窗口容易放大调度、后台负载和变频造成的波动。
- 独立延迟测量覆盖 141 个配置、705 次运行，共 83,200,054 条记录。其中成功 API 与包含重试各有 40,960,000 条，另有 1,280,054 条失败调用样本。成功调用与重试至成功可能描述同一操作。双读时钟探测的中位数和 P95 为 39 ns 和 42 ns，低纳秒结果适合在同一协议下比较。
- 回收轨迹有 6,553,600 条 Pop 记录。CAS 诊断完成 12 次预热和 60 次正式运行。探针运行与正式吞吐量分开，正文的吞吐量来自无统计插桩的操作窗口。
- perf 共运行 1,060 次，取得 1,834 条可用事件记录。520 条调度软件事件受用户态过滤限制，26 条因计数运行比例低于 85% 排除。需要内核事件的探测受权限限制，三次 `perf c2c` 尝试均未打开所需事件。保留缺失状态和失败原因。[数据核对](data/audit.json) · [PMU 缺失统计](data/perf_unavailable_summary.csv)

硬件事件使用 P-Core 用户态 PMU。Cycles 与 Instructions 同组采集并从同一运行计算 IPC，其余事件按 Cache、L1、TLB、Branches 分组。计数覆盖整个被测进程，包括初始化、线程创建、验证和清理，归一化时以成功 API 次数为分母。短工作负载的 PMU 成本含较高比例的测量窗口外开销。

## B1 — 纯 Push 与纯 Pop

8 B Payload、单 Worker 时，`SingleLockQueue` 的中位吞吐量为 28.89 M Push/s 与 34.58 M Pop/s，`MPMCQueue` 为 121.38 与 82.81，Cached Index SPSC 为 742.33 与 250.20。独立成功调用采样中，三者 Pop 的 P50 分别为 38、17 和 14 ns，处在需考虑计时开销的量级。

Ring 在计时前分配连续槽位，之后复用槽位。链式结构的 Push 分配节点，Pop 直接释放或登记退休，指针追踪与分配成本共同进入测量。延迟回收把部分释放移出当前操作，最终清理和 Push-only 校验 drain 单独计时。[成功调用延迟](figures/b1_latency.svg) · [纯操作退休量](data/pure_operation_retirement.csv)

![B1 单 Worker 纯操作吞吐量](figures/b1_throughput.svg)

## B2 — 交替 Push/Pop

`MutexStack` 在 1、2、4 个混合 Worker 下分别为 78.71、20.07、14.26 M ops/s，`RetiredTreiberStack` 为 40.74、12.49、11.76 M ops/s。`HazardQueue` 在同一组三种布局为 29.30、7.98、8.40 M ops/s。多线程引入对共享锁、栈顶或队列端点的竞争，Hazard Pointer 还需发布保护并重新验证。

单 Worker 交替操作使活跃工作集较小。直接释放的节点有机会被后续分配复用，Ring 会复用已有槽位。实验记录的是端到端操作成本，allocator 复用及其贡献未被单独测量。

![B2 交替操作吞吐量](figures/b2_interleaved.svg)

## B3 — 持续传输

下表以成功传输的元素计数，单位为 M items/s。一次完整传输对应一次成功 Push 和一次成功 Pop，因此 API 吞吐量使用两倍的数值。

| 实现 | 1P1C | 2P2C | 4P4C | 8P8C |
|---|---:|---:|---:|---:|
| MutexStack | 4.23 | 3.78 | 3.50 | 1.89 |
| RetiredTreiberStack | 6.52 | 3.93 | 3.79 | 2.18 |
| SingleLockQueue | 5.36 | 4.28 | 2.70 | 1.45 |
| TwoLockQueue | 4.90 | 4.31 | 3.34 | 1.44 |
| HazardQueue | 3.89 | 3.59 | 2.63 | 1.04 |
| MPMCQueue | 52.42 | 12.54 | 7.31 | 3.48 |
| Cached Index SPSC | 132.80 | — | — | — |

两个 Stack 都受同一栈顶约束。批量回收版本在 1P1C 的差距较大，到 4P4C 仅领先约 8%。TwoLock 在 4P4C 允许入队与出队的临界区并行，同向竞争仍存在。HazardQueue 还有保护、验证和可能的 Helping 路径，当前数据未隔离各自的成本。MPMC Ring 避免逐节点分配，多个同向线程仍会竞争同一票号。SPSC 依靠专属索引取得较高吞吐量，适用线程模型为 1P1C。8P8C 的 16 Worker 使用 8 个 P-Core 与 8 个 E-Core，线程数与核类型同时变化。

![B3 持续传输的吞吐量、重试及尾延迟](figures/b3_churn.svg)

## B4 — 批次

1P1C 的 Cached Index 从 Batch 1 的 3.07 M items/s 提升至 Batch 64 的 33.50、Batch 1024 的 94.43。MPMC Ring 从 2.89 提升至 31.34 和 56.41，中间的 Batch 256 回落至 28.55。更大的批次降低了每元素经历阶段 Barrier 的频率，也改变空队列重试和线程交错。数据结构仍逐元素调用，结果包含阶段同步，单线程 Burst 与双线程传输也有不同的同步成本。

![B4 批大小与传输成本](figures/b4_batch.svg)

## B5 — Cache / TLB

| `uint64_t` 实例 | Read / Write 偏移 | 两个缓存索引偏移 | `sizeof` / 对齐 |
|---|---|---|---|
| Basic SPSC | 32 / 40 B | — | 48 / 8 B |
| Padding-only | 64 / 128 B | — | 192 / 64 B |
| Cached Index | 64 / 128 B | 192 / 256 B | 320 / 64 B |

Padding-only 由基础版生成。Cached Index 在本地缓存对端读写位置，仅在本地判断可能满或空时刷新。16 KiB 至 64 MiB 是目标值，实际环形工作集按槽位大小和容量计算。深队列突发组另行计量，15 组匹配比较使用 1P1C 传输模式。

- Cached Index 在 **13/15** 组的中位吞吐量高于基础版。其中 **6/15** 组的最慢一次仍高于基础版最快一次。仅 Padding 在 **7/15** 组中位吞吐量更高。
- 8 B Payload、4 MiB 目标组中，Basic / Padding-only / Cached Index 分别为 91.88 / 113.35 / 146.58 M items/s，用户态 Cycles/op 为 39.33 / 42.03 / 31.34，IPC 为 1.71 / 1.62 / 2.12。
- 同组的 LLC Miss/op 分别为 0.091 / 0.103 / 0.143，DTLB 读 Page Walk/op 为 0.0024 / 0.0021 / 0.0022。Cached Index 在该组具有更高的 LLC Miss/op 和更低的周期成本。普通 Cache Miss 无法定位 False Sharing，完成的 Page Walk 只涵盖需要走页表的部分事件。三次 `perf c2c` 均因权限未采集到数据。[PMU 周期和 IPC](figures/b5_pmu_cost.svg) · [Cache Miss 与 Page Walk](figures/b5_pmu_misses.svg)

![B5 实际环形槽位工作集与吞吐量](figures/b5_working_set.svg)

## B6 — Hazard Pointer 批量回收

生产实现 H = 64 个记录 × 3 槽 = 192，采用 2H = 384 阈值。每次扫描、2H、4H 和 8H 四组均以一个消费者排空预填充结构。Mutex 直接释放对照为 37.74 M Pop/s（Stack）和 34.93 M Pop/s（Queue）。两种 Hazard Pointer 结构的每次扫描组只达到 11.60 和 7.55 M Pop/s。

下表基于每组 655,360 个插桩 Pop。扫描成本按实际扫描样本取均值，每节点成本以扫描总时间除以同期实际释放的节点总数。吞吐量列来自独立无回收轨迹运行。

| 策略 | Scan/Pop | 平均 Scan，Stack / Queue（µs） | 扫描 ns/释放节点，Stack / Queue | 中位 M Pop/s，Stack / Queue |
|---|---:|---:|---:|---:|
| 每次 | 100% | 0.078 / 0.086 | 77.53 / 85.72 | 11.60 / 7.55 |
| 2H | 0.2602% | 5.94 / 5.31 | 15.48 / 13.82 | 27.42 / 23.40 |
| 4H | 0.1297% | 12.18 / 13.74 | 15.87 / 17.89 | 18.39 / 26.44 |
| 8H | 0.0648% | 19.49 / 20.26 | 12.69 / 13.19 | 25.63 / 17.41 |

批量扫描降低了每个节点分摊的扫描时间，单次扫描却更长。以 2H 为例，RetiredTreiberStack 的普通 Pop P99 / P99.9 / P99.99 / Max 为 76 / 86 / 292 / 20,294 ns，带扫描路径分别为 13,848 / 18,649 / 18,652 / 18,652 ns。HazardQueue 的对应普通路径为 76 / 128 / 344 / 56,074 ns，扫描路径为 11,415 / 13,015 / 18,450 / 18,450 ns。无扫描样本也可能受到调度等外部因素影响。2H 路径有 1,705 次扫描，条件 P99.99 的 nearest rank 已是该组最大值。

| 结构与阈值 | 全部 Pop P99（ns） | P99.9（ns） | P99.99（ns） | Max（ns） |
|---|---:|---:|---:|---:|
| MutexStack | 52 | 84 | 396 | 35,578 |
| RetiredTreiberStack 2H | 76 | 5,175 | 11,966 | 20,294 |
| RetiredTreiberStack 4H | 72 | 8,847 | 21,392 | 52,624 |
| RetiredTreiberStack 8H | 43 | 114 | 21,394 | 43,885 |
| SingleLockQueue | 73 | 153 | 410 | 10,569 |
| HazardQueue 2H | 76 | 4,942 | 9,824 | 56,074 |
| HazardQueue 4H | 77 | 9,791 | 20,456 | 29,193 |
| HazardQueue 8H | 53 | 140 | 24,119 | 30,668 |

4H 到 8H 时，扫描比例从 0.1297% 降到 0.0648%，跨过全体样本 P99.9 的 0.1% 尾部份额。Stack 的 P99.9 因此从 8,847 ns 降到 114 ns，P99.99 仍约为 21.4 µs。Queue 也出现同样的分位数跳变，P99.99 反而从 20.46 µs 升到 24.12 µs。条件扫描 P99 在两种结构上均上升。P99.9 的变化主要反映慢路径频率及其所在分位，衡量单次慢路径应查看条件分布。[条件尾延迟](figures/b6_paths.svg) · [路径汇总](data/reclamation_path_summary.csv)

![B6 全部 Pop 样本的尾延迟](figures/b6_overall_tail.svg)

| 策略 | 平均 / 峰值退休节点 | 平均 / 峰值 Stack 节点存储（KiB） | 平均 / 峰值 Queue 节点存储（KiB） | 固定 RetiredList（KiB） |
|---|---:|---:|---:|---:|
| 每次 | 0 / 1 | 0 / 0.016 | 0 / 0.023 | 192.5 |
| 2H | 191.4 / 384 | 2.99 / 6 | 4.49 / 9 | 192.5 |
| 4H | 383.0 / 768 | 5.98 / 12 | 8.98 / 18 | 384.5 |
| 8H | 765.5 / 1,536 | 11.96 / 24 | 17.94 / 36 | 768.5 |

1. 退休节点尚未 `delete`，按 Stack 16 B、Queue 24 B 的节点本体计算。单消费者退出后，2H 两种结构均有 128 个待回收节点，4H 和 8H 各有 512 个，记录中由容器析构释放。平均值在每次 Pop 后采样，峰值含扫描即将执行时的节点。
2. 固定 Buffer 为每容器 64 个指针数组及长度字段，即使只用一个消费者也承担全部固定元数据。每次扫描变体仍保留 2H 大小的 Buffer，4H 和 8H 各按实验阈值扩大。
3. `mallinfo2` 的 arena 与空闲堆块字段反映 allocator 状态，包含其他分配和线程缓存的影响。已经 `delete` 的块仍可能由 allocator 持有，这些字段无法换算为进程 RSS。

这里同时只有一个回收消费者，长期 Hazard Protection 或多个消费者分摊到不同 Buffer，都会改变扫描命中率、节点滞留及尾延迟。[扫描、吞吐量和峰值](figures/b6_threshold.svg) · [样本轨迹](figures/b6_trace.svg) · [回收汇总](data/reclamation_summary.csv)

## B7 — CPU Affinity

每个 Worker 由线程设置并验证 CPU 亲和性。单 CPU 用 0，SMT 用 0/1，独立 P-Core 用 0/2 或 0/2/4/6，2:1 超额订阅用 0/2/0/2，未绑核沿用 0–31 的可运行集合，可能使用 E-Core。表中延迟为 Pop 含重试的 P99.9，切换次数为每千次成功 API 调用的 Worker 切换中位数。CAS 列来自独立插桩诊断，每次有 65,536 个成功操作。

| MPMC Ring 2P2C Churn | M items/s | Pop P99.9（µs） | 切换 / 千次调用 | CAS 尝试中位数 | CAS 失败率中位数 |
|---|---:|---:|---:|---:|---:|
| 单逻辑 CPU | 44.42 | 4.36 | 2.09 | 65,536 | 0.00% |
| 四个独立 P-Core | 11.49 | 1.86 | 1.11 | 102,756 | 36.22% |
| 两个 P-Core 超额订阅 | 11.39 | 101.93 | 5.36 | 87,944 | 25.48% |
| 未绑核 | 9.48 | 2.85 | 1.08 | 105,397 | 37.82% |

单 CPU 让 Worker 分时执行，避免多个核心同时争用同一票号，也可能减少跨核一致性通信。诊断捕获了 CAS 竞争差异，无法单独量化缓存一致性的贡献。超额订阅降低了 CAS 失败率，同时观察到更多切换和更长的 Pop 尾延迟。在 MPMC 1P1C 中，同核 SMT 达 67.91 M items/s，高于单 CPU 的 44.77 和独立 P-Core 的 50.21。1P1C 各布局的诊断均没有同向票号 CAS 失败。Cached Index 的 Batch 64 组在 SMT 达到 91.38 M items/s，单 CPU 为 36.77。布局效果随角色、波次大小与共享状态变化。

![B7 2P2C 持续传输的吞吐量、尾延迟及切换](figures/b7_affinity_2p2c.svg)

[独立 CAS 诊断图](figures/b7_cas_diagnostic.svg) · [CAS 汇总](data/cas_summary.csv) · [Affinity 汇总](data/affinity_results.csv)

## 复现

从仓库根目录执行。需要支持 C++20 的 GCC 或 Clang、CMake、Ninja、Python 3、Linux pthread affinity API。PMU 需要 `perf`，绘图 Python 需要 Matplotlib。本轮使用已有 Matplotlib 环境。

```bash
python3 -B lab05/benchmarks/scripts/run.py smoke \
    --output build/lab05-benchmark/reproduce-smoke
python3 -B lab05/benchmarks/scripts/run.py pilot \
    --output build/lab05-benchmark/reproduce-pilot
python3 -B lab05/benchmarks/scripts/run.py formal \
    --output build/lab05-benchmark/reproduce
# 单组运行示例
python3 -B lab05/benchmarks/scripts/run.py formal --groups B6 \
    --output build/lab05-benchmark/reproduce-b6
# 汇总和绘图使用带 Matplotlib 的 Python
python3 -B lab05/benchmarks/scripts/run.py summarize \
    --output build/lab05-benchmark/reproduce
python3 -B lab05/benchmarks/scripts/run.py pack \
    --output build/lab05-benchmark/reproduce
```

默认构建 `build/lab05-benchmark/release`，可用 `--build` 指定。正式输出目录须为空。构建命令使用 `-DLAB05_BUILD_BENCHMARKS=ON`。脚本依据 `lscpu` 和实际 cpuset 推导布局，对缺少合适 CPU 的配置记录跳过。命令外置超时为 90 秒。单次命令示例。

```bash
build/lab05-benchmark/release/benchmarks/lab05_bench \
    mpmc_ring transfer 65536 2 2 4096 1024 8 - - 0 2 4 6
```

参数依次为实现、模式、元素总数、P 数、C 数、容量、批大小、Payload 字节数、延迟输出、回收输出、每个 Worker 的 CPU ID。混合线程数由 P 参数表示，纯 Pop 由 C 参数表示，`-1` 表示未绑核。

## 结果文件

仓库保存精简汇总和精选 SVG。原始结果包保留运行记录、环境、哈希、测试日志和下表文件，未纳入版本控制。将现有结果包解压到新目录即可运行 `summarize` 并生成全套图，无需执行 `formal`。本次结项用原有样本重算了 P99.99，原始文件哈希保持一致。[汇总数据](data/) · [精选图表](figures/)

| 文件 | 内容 |
|---|---|
| `manifest.json`、`cases.csv`、`environment.txt` | 冻结矩阵、实际环境、Git 及运行协议 |
| `warmups.csv`、`throughput_raw.csv`、`throughput_summary.csv` | 单次吞吐量数据和聚合统计 |
| `latency_runs.csv`、`latency_samples.csv.gz`、`latency_summary.csv` | 分离延迟运行、采样及分位数。操作 `p/c` 为 Push/Pop，类别 `s/f/r` 为成功 API、失败 API、含重试 |
| `perf_probe.txt`、`perf_raw.csv`、`perf_summary.csv`、`perf_logs/` | PMU 探测、每重复事件状态、复用比和归一化指标 |
| `reclamation_runs.csv`、`reclamation_trace.csv.gz` | 每运行内存与扫描统计、逐次 Pop 及实际 Buffer 状态 |
| `reclamation_summary.csv`、`reclamation_path_summary.csv`、`pure_operation_retirement.csv` | 退休滞留、条件延迟以及 B1 伴随退休量 |
| `affinity_results.csv`、`cas_raw.csv`、`cas_summary.csv` | 绑核汇总及独立 CAS 计数 |
| `run.log`、`failures.csv`、`verification/` | 测量命令、失败情况、Smoke/Pilot、测试与 Sanitizer 日志 |
| `audit.json`、`findings.md`、`figures/` | 数据验收、简要事实及自动生成的 SVG |

历史 Release 测试日志为 139/142 通过，三项失败属于未进入 Benchmark 的 MPMC 特殊边界。结项时按实验范围移除对应三项，重新运行的 Release、Debug 均为 139/139。历史回收变体的 16 条 ASan + UBSan/LSan 与 TSan 短轨迹全部通过。[正确性测试范围与命令](../README.md)
