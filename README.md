# Cpp-Concurrency-in-Action-Labs

基于《C++ Concurrency in Action》（第二版）与《Operating Systems: Three Easy Pieces》（OSTEP）的 C++ 并发编程学习实验仓库。

通过手写并发数据结构、正确性测试、Benchmark 和 Linux 性能分析工具，加深对并发编程、同步机制、内存模型及底层性能的理解。

## 实验列表

| Lab | 主题 | 主要内容 |
|---|---|---|
| [Lab01](lab01/) | Mutex vs. Spinlock | Mutex、TAS、TTAS、PAUSE、CPU 拓扑、锁竞争与性能分析 |
| [Lab02](lab02/) | Bounded Blocking Queue | CV、Semaphore、MPMC、ThreadSanitizer、CPU Affinity、perf |
| [Lab03](lab03/) | Atomic Operations & Memory Ordering | 原子操作汇编、内存序、共享原子计数、x86-TSO、Store Buffering |
| [Lab04](lab04/) | Scalable Counter Benchmark | Mutex、relaxed Atomic、分片、False Sharing、Threshold、Accuracy、读写竞争 |
| [Lab05](lab05/) | Concurrent Data Structures | Stack、Linked Queue、Ring Queue、Hazard Pointer、CPU Affinity |

## 实验精选

### Lab01 — Mutex vs. Spinlock

在 8 Worker、独立 P-Core 的短临界区竞争实验中，TTAS 的吞吐量约为 TAS 的 1.87 倍。实验还比较了 PAUSE、SMT、超额订阅和临界区长度对锁性能的影响。[实验报告与复现](lab01/README.md)

### Lab02 — Bounded Blocking Queue

CV 和 Semaphore 队列分别通过 39 项与 12 项正确性测试及 TSan 验证。容量 256 的 CV 4P4C 在 4 个 P-Core 上达到 5.82 M items/s，在 8 个 P-Core 上为 4.16 M items/s。容量、同步协议和拓扑共同影响吞吐量。[实验报告与复现](lab02/README.md)

![CV 与 Semaphore 队列对照](lab02/figures/cv_vs_semaphore.svg)

### Lab03 — Atomic Operations & Memory Ordering

共享 Atomic Counter 中，relaxed FetchAdd 的单线程中位吞吐量为 305.76 Mops/s，双独立核心时为 144.23 Mops/s。Store Buffering 的双独立核心实验中，relaxed 组观察到 33.7097% 的 `(0,0)` 结果，两个 seq_cst 配置各 100 万轮均未观察到该结果。[实验报告与复现](lab03/README.md)

### Lab04 — Scalable Counter Benchmark

六种计数器对照全局共享状态、分片、缓存行对齐及局部批量提交。48 项正确性测试全部通过，B1–B6 含 216 个性能配置、1,080 次正式性能测量及 4,034 条随机准确性记录。

| Counter | 设计 |
|---|---|
| C1 | Global Mutex |
| C2 | Global Atomic (`memory_order_relaxed`) |
| C3 / C4 | Sharded Counter / 64 B 对齐 Sharded Counter |
| C5 / C6 | Approximate Counter / 64 B 对齐 Approximate Counter |

- 24 Worker 下，C4 达到 1289.77 M updates/s，约为 C3 的 9.40 倍。
- 32 Worker 下，C6 的 threshold 从 64 增至 1024，中位吞吐量从 369.03 提升至 1341.48 M updates/s。较大 threshold 区间的样本范围重叠，同时理论误差上界随 threshold 增大。
- 4 Updater 的持续精确读取场景中，C4/C6 分别保留纯更新吞吐量的约 6.5% 和 4.7%，体现读取语义与更新扩展性的权衡。

![六种 Counter 吞吐量扩展性](lab04/figures/scalability.svg)

![Approximate Counter Threshold Sweep](lab04/figures/threshold_throughput.svg)

[完整实验报告、数据与复现](lab04/README.md)

### Lab05 — Concurrent Data Structures

对照 Stack、Linked Queue 和 Ring Queue 的同步设计，涵盖 Hazard Pointer 批量延迟回收、SPSC 的 Cache Line Padding 与 Cached Index，以及按槽位序列号同步的 MPMC Ring Queue。最终 Release CTest 通过 139 项，B1–B7 完成 1,800 次正式吞吐量测量，并单独分析 CPU Affinity、CAS 竞争和回收尾延迟。[实现与正确性测试](lab05/README.md) · [性能报告、图表与复现](lab05/benchmarks/README.md)

## 实验环境

- C++20
- Arch Linux x86-64
- Intel Core i9-14900HX，8 P-Core、16 E-Core、24 物理核心、32 逻辑 CPU
- GCC、Python、Matplotlib
- perf、strace、taskset、hyperfine、ThreadSanitizer

各实验的具体实现、测试方法、性能数据、实验结论及复现命令见对应目录下的 README。

## 参考资料

- Anthony Williams — *C++ Concurrency in Action, Second Edition*
- [Operating Systems: Three Easy Pieces](https://pages.cs.wisc.edu/~remzi/OSTEP/)
- [cppreference](https://en.cppreference.com/)

本仓库以学习和实验为目的，不以生产级并发库为目标，随学习进度持续更新。
