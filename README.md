# Cpp-Concurrency-in-Action-Labs

基于《C++ Concurrency in Action》（第二版）与《Operating Systems: Three Easy Pieces》（OSTEP）的 C++ 并发编程学习实验仓库。

通过手写并发数据结构、正确性测试、Benchmark 和 Linux 性能分析工具，加深对并发编程、同步机制、内存模型及底层性能的理解。

## 实验列表

| Lab | 主题 | 主要内容 |
|---|---|---|
| [Lab01](lab01/) | Mutex vs. Spinlock | Mutex、TAS、TTAS、PAUSE、CPU 拓扑、锁竞争与性能分析 |
| [Lab02](lab02/) | Bounded Blocking Queue | CV、Semaphore、MPMC、ThreadSanitizer、CPU Affinity、perf |

## 实验环境

- C++20
- Arch Linux x86-64
- Intel Core i9-14900HX
- GCC、Python、Matplotlib
- perf、strace、taskset、hyperfine、ThreadSanitizer

各实验的具体实现、测试方法、性能数据、实验结论及复现命令见对应目录下的 README。

## 参考资料

- Anthony Williams — *C++ Concurrency in Action, Second Edition*
- [Operating Systems: Three Easy Pieces](https://pages.cs.wisc.edu/~remzi/OSTEP/)
- [cppreference](https://en.cppreference.com/)

本仓库以学习和实验为目的，不以生产级并发库为目标，随学习进度持续更新。