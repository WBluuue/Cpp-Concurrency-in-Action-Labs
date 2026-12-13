# Lab02 — Bounded Blocking Queue

## 实验简介

本实验实现并验证两种有界阻塞队列，比较队列容量、生产者与消费者数量、CPU 拓扑对吞吐量和 CPU 成本的影响。CV Queue 使用互斥量和条件变量，Semaphore Queue 使用互斥量和计数信号量。

## 实现与正确性

| 实现 | 同步方式 | 线程退出 |
|---|---|---|
| [CV Queue](bounded_blocking_queue.hpp) | 单 Mutex 保护 `std::queue`，两个条件变量分别等待可读和可写，持锁通知 | 支持 `close()`，消费者可排空剩余元素 |
| [Semaphore Queue V0](semaphore_blocking_queue.hpp) | 单 Mutex 保护 `std::queue`，两个计数信号量分别记录元素和空位，解锁后释放许可 | 当前接口以固定生产、消费配额退出，未实现关闭协议 |

两种实现的元素异常安全暂未完善。Semaphore 的有效队列容量为 1 到 `std::counting_semaphore<>::max()`。`try_acquire` 允许虚假失败，测试对预期成功的 try 操作最多尝试 64 次。

| 测试 | 常规 | `-DNDEBUG` | TSan |
|---|---:|---:|---:|
| [CV](main.cpp) | 39/39 | 39/39 | 39/39 |
| [Semaphore](semaphore_test.cpp) | 12/12 | 12/12 | 12/12 |

两组覆盖 FIFO、容量、move-only 所有权、等待场景及多线程数据完整性。CV 另测关闭协议，Semaphore 的 4P4C 压力用例在容量 1 下传输 40 万个元素。六次验收运行均以退出码 0 结束，TSan 未报告数据竞争。[正确性与 TSan 记录](data/test_results.txt)

## 实验环境与方法

| 项目 | 配置 |
|---|---|
| CPU | Intel Core i9-14900HX，8 个 P-Core、16 个 E-Core，32 个逻辑 CPU |
| 系统与工具链 | Arch Linux x86-64，Linux 6.18.64-1-lts，GCC 16.2.1，glibc 2.44 |
| 性能构建 | `g++ -std=c++20 -O3 -DNDEBUG -Wall -Wextra -Wpedantic -pthread` |
| 传输 | `std::uint64_t`，每次固定 400,000 个元素，使用新建空队列 |
| 计时 | latch 协调起跑和结束，`steady_clock` 测 Wall Time，`CLOCK_PROCESS_CPUTIME_ID` 测进程 CPU Time |
| 指标 | 吞吐量为元素数 / Wall Time。CPU ns/item 为 CPU Time 的纳秒数 / 元素数 |

Benchmark 的计时区间覆盖同步和传输，计数与 checksum 在计时结束后校验。CPU ns/item 是进程消耗的平均 CPU 时间，无法代表单次入队或出队延迟。`taskset` 约束线程可运行的 CPU 集合，线程落点由系统调度。

| 阶段 | 配置数 | 每组正式测量 | 正式 / 预热 |
|---|---:|---:|---:|
| [CV 基础 Benchmark](data/baseline/) | 20 | 5 | 100 / 20 |
| [CPU 拓扑](data/topology/) | 17 | 5 | 85 / 17 |
| [perf](data/perf_futex/) | 8 | 3 | 24 / 8 |
| [CV vs. Semaphore](data/comparison/) | 14 | 3 | 42 / 14 |
| **合计** | | | **251 / 59** |

汇总使用正式样本，预热另存。归档环境文件保留历史运行路径。对照实验在同一轮重测 CV，两个实现相邻运行并按轮次交替先后。

## 实验结果

### 1. 容量与线程数量

![CV 容量、吞吐量与 CPU 成本](figures/capacity_throughput.svg)

- 容量为 1 时，生产和消费必须频繁交接。CV 的 1P1C 中位吞吐量约为 0.34 M items/s，容量 256 时升至 6.37 M items/s。
- 多个 Worker 共享一个 Mutex。容量 256 时，4P4C 吞吐量降至 3.61 M items/s，单位元素 CPU 成本上升。
- 容量从 256 增至 4096 的收益较小，方向随线程组合与布局变化，无法从本轮样本确定稳定优势。

### 2. CPU 拓扑

![CV 在不同 CPU 布局下的结果](figures/cpu_topology.svg)

- 容量 256 的 1P1C 在单逻辑 CPU、SMT 和两个独立 P-Core 上分别达到 17.18、9.68、9.30 M items/s。
- 4P4C 在 2、4、8 个 P-Core 上分别达到 2.86、5.82、4.16 M items/s。八核的 CPU ns/item 约为四核的 2.42 倍。
- 单 CPU 可能减少并行竞争 Mutex 和跨核共享状态的开销。八个 Worker 在四核上的结果也说明适度超额订阅值得考虑。两者都受工作负载与调度影响。

### 3. perf

![容量 256 的用户态 PMU 指标](figures/perf_metrics.svg)

- 容量 256 的 1P1C 在单 CPU 上约用 358 instructions/item，高于 SMT 的 292，但 IPC 约为 1.33，cycles/item 从 SMT 的 417 降至 270。
- 4P4C 从四个 P-Core 增至八个 P-Core，instructions/item 增加约 0.8%，cycles/item 增加约 79.7%。跨核共享可能增加等待成本，Cache References 与 Cache Misses 无法直接判定 Cache Line Ping-pong。
- PMU 计数仅覆盖用户态，统计区间是整个被测进程。完整 Context Switches 和 CPU Migrations 因权限限制保留为缺失值。
- 自动化 Futex Trace 的 24 次尝试均被 ptrace 权限拒绝。[错误记录](data/perf_futex/errors.log)随数据保留。作者曾在本地终端手动验证代表性配置，未取得完整的 Futex 对照矩阵。

### 4. CV vs. Semaphore

![两种队列的吞吐量与 CPU 成本](figures/cv_vs_semaphore.svg)

| Model | Capacity | Layout | CV (M/s) | Semaphore (M/s) |
|---|---:|---|---:|---:|
| 1P1C | 1 | Single CPU | 0.426 | 0.615 |
| 1P1C | 1 | 2 P-Cores | 0.338 | 4.958 |
| 1P1C | 256 | Single CPU | 16.574 | 25.419 |
| 1P1C | 256 | SMT | 11.255 | 8.648 |
| 1P1C | 256 | 2 P-Cores | 9.399 | 6.299 |
| 4P4C | 256 | 4 P-Cores | 5.903 | 5.543 |
| 4P4C | 256 | 8 P-Cores | 4.337 | 3.112 |

![两个独立 P-Core 上的 SPSC 样本](figures/semaphore_variability.svg)

- 容量 1、独立 P-Core 的 Semaphore 中位吞吐量是 CV 的 14.68 倍，但三次样本分布为约 0.93、4.96、4.99 M items/s，稳定加速尚未得到验证。
- 容量 256、独立 P-Core 的 Semaphore 有两次约 5.52–6.30 M items/s，一次达 24.61 M items/s。散点图保留这些样本，并展示每次的平均 CPU 核数。
- 两个实现的 4P4C 都在八核布局下降速。优势随容量和拓扑变化，通知与许可释放的位置也影响这组完整实现的比较。

## 实验结论

1. 多线程校验应覆盖元素恰好消费一次。单消费者记录可用于检验 FIFO，多消费者记录适合检查数据完整性。
2. 应把容量作为独立变量，容量过小会放大交接成本，扩容收益也有边界。
3. 线程数、可用核数和 SMT 布局需要一起记录，增加核心未必提高共享队列的吞吐量。
4. 吞吐量、单位元素 CPU 成本和用户态 PMU 计数提供不同视角。同期采样与完整权限决定了可解释的范围。
5. 对照实现时应保留原始样本和执行顺序，三次观测的 Min–Max 只描述这三次测量的范围。

## 复现方法

以下命令从仓库根目录执行，需支持 C++20 的 g++、Bash、Python 3、timeout 和 taskset。拓扑脚本会预检 i9-14900HX 主机和 CPU 集合，perf 阶段额外需要 perf 和 strace 可执行文件及相应权限。生成图表需 Python 环境中的 Matplotlib。

### 正确性与 TSan

~~~bash
mkdir -p build/lab02-checks
for test in main semaphore_test; do
    g++ -std=c++20 -O2 -g -Wall -Wextra -Wpedantic -pthread \
        "lab02/$test.cpp" -o "build/lab02-checks/$test"
    timeout 120s "build/lab02-checks/$test"
    g++ -std=c++20 -O1 -g -Wall -Wextra -Wpedantic -pthread \
        -fsanitize=thread -fno-omit-frame-pointer "lab02/$test.cpp" -o "build/lab02-checks/$test-tsan"
    TSAN_OPTIONS=halt_on_error=1 timeout 180s "build/lab02-checks/$test-tsan"
done
~~~

复现 NDEBUG 测试时，在第一条编译命令中加入 `-DNDEBUG`。

### 单次 Benchmark

~~~bash
g++ -std=c++20 -O3 -DNDEBUG -Wall -Wextra -Wpedantic -pthread lab02/benchmark.cpp -o lab02/bench
timeout 60s taskset -c 2,4 lab02/bench 1 1 256 400000
timeout 60s taskset -c 2,4 lab02/bench 1 1 256 400000 semaphore_queue
~~~

### 四个实验与图表

~~~bash
bash lab02/script/run_benchmark.sh
python3 lab02/script/run_topology.py
python3 lab02/script/run_perf_futex.py
python3 lab02/script/run_comparison.py
python3 lab02/script/plot_results.py
~~~

实验脚本每次在 `build/lab02-benchmark/` 下创建独立目录。图表脚本读取 `data/` 的归档 CSV 并写入 `figures/`，可独立运行。权限不足时 perf 脚本仍保留可用计数以及 Futex 失败记录，并以非零状态结束。
