# Lab05 — Concurrent Data Structures

对照全局锁、细粒度锁、CAS 和 Hazard Pointer，观察 Stack、Linked Queue 与 Ring Queue 的正确性、并发吞吐量，以及回收的时间和空间开销。

## 数据结构

| 类别 | 实现 | 同步与并发范围 | 节点管理与特点 |
|---|---|---|---|
| Stack | `MutexStack` | 全局 Mutex，支持并发 Push/Pop | 链式节点，出栈后直接释放 |
| Stack | `TreiberStack` | 栈顶 CAS，支持并发纯 Push，Pop 须串行且与 Push 分阶段 | 验证 Treiber 算法，缺少安全并发回收 |
| Stack | `RetiredTreiberStack` | 栈顶 CAS + Hazard Pointer，支持并发 Push/Pop | 已出栈节点先进入 Retired Buffer，再批量扫描释放 |
| Linked Queue | `SingleLockQueue` | 全局 Mutex，支持 MPMC | Dummy Head，出队时替换并释放旧头节点 |
| Linked Queue | `TwoLockQueue` | 头尾 Mutex + 原子 `next`，支持 MPMC | 入队与出队分用锁，旧 Dummy Head 由消费者释放 |
| Linked Queue | `MichaelScottQueue` | 头尾 CAS + Helping，支持并发纯 Push，Pop 须串行且与 Push 分阶段 | 验证 Michael–Scott 算法，缺少安全并发回收 |
| Linked Queue | `HazardQueue` | Michael–Scott 算法 + Hazard Pointer，支持 MPMC | 保护仍可能被其他线程访问的节点，延迟释放旧头节点 |
| Ring Queue | `MutexRingQueue` | 全局 Mutex，支持 MPMC | 有界环形数组，反复复用槽位 |
| Ring Queue | `SPSCRingQueue` | Acquire/Release 索引，限单生产者、单消费者 | 有界环形数组，基础版本 |
| Ring Queue | `CacheLineUpQueue` | 同一 SPSC 约束，分离缓存行并缓存对端索引 | 减少读取对端共享索引的次数 |
| Ring Queue | `MPMCQueue` | CAS 预订位置，按槽位序列号发布与释放，支持 MPMC | 有界环形数组，`try_*` 失败表示目标位置暂不可用 |

Hazard Pointer 版本通过延迟释放，让仍被其他线程保护的节点保持有效。分配器 `new` / `delete` 的进度保证需要单独考虑。`MPMCQueue` 中暂停的 Worker 可以占住尚未发布或释放的槽位，因此 CAS 本身无法提供严格的 lock-free 进度保证。

本实验的 MPMC Ring Queue 不处理容量为 1、序列计数器溢出回绕以及元素操作抛异常等边界情况。

## 正确性验证

最终 Debug 和 Release 构建均通过 **139/139 项 CTest**。测试覆盖 LIFO/FIFO、对象生命周期、容量和槽位复用、多线程数据完整性、小规模并发历史、Hazard Pointer 保护与回收，以及 Helping、CAS 竞争和槽位预订的受控交错。受控交错测试使用独立生成的插桩版本。

历史回收实验中，四种回收策略在两种结构上分别通过 ASan + UBSan（启用泄漏检测）和 TSan 短轨迹，共 16 次。本次结项复跑了完整的原生 Debug 和 Release CTest。有限测试用于发现实现缺陷，算法与进度保证仍需结合实现推理。

从仓库根目录执行，`Release` 可替换为 `Debug` 并使用单独的构建目录。

```bash
cmake -S lab05 -B build/lab05-release -DCMAKE_BUILD_TYPE=Release
cmake --build build/lab05-release --parallel
ctest --test-dir build/lab05-release --output-on-failure --no-tests=error
```

## 性能实验

| 组别 | 对照 |
|---|---|
| B1 / B2 | 纯 Push、纯 Pop 与交替 Push/Pop |
| B3 / B4 | 多线程持续传输与批次大小 |
| B5 | 缓存行对齐、索引缓存、工作集与 PMU |
| B6 | Hazard Pointer 回收频率、Pop 尾延迟与待回收内存 |
| B7 | CPU Affinity、线程切换和 CAS 竞争 |

![B3 持续传输吞吐量](benchmarks/figures/b3_churn.svg)

- B3 中 `MPMCQueue` 从 1P1C 的 52.42 M items/s 降至 8P8C 的 3.48 M items/s。专用 Cached Index SPSC 在 1P1C 达到 132.80 M items/s。
- B5 中 Cached Index 在 15 组匹配配置中的 13 组中位吞吐量高于基础 SPSC，单独 Padding 在 7 组中高于基础版本。
- B6 中批量回收减少了扫描频率，也让更多节点等待释放。P99.99 能看到部分被 P99.9 跳过的低频扫描。
- B7 中 MPMC Ring 的 2P2C 持续传输在单逻辑 CPU 上为 44.42 M items/s，在四个独立 P-Core 上为 11.49 M items/s。独立插桩运行分别观察到零 CAS 失败和 36.22% 的中位 CAS 失败率。

[完整实验报告、汇总数据及复现命令](benchmarks/README.md)
