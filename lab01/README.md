# Lab01 — Mutex vs. Spinlock

本实验对比 `std::mutex`、TAS、TTAS 和 TTAS + PAUSE 在不同竞争程度、CPU 拓扑及临界区长度下的性能，结合《C++ Concurrency in Action》与 OSTEP 理解原子操作、缓存一致性、Futex 和线程调度对锁性能的影响。

## 1. 锁策略

| 策略 | 实现 |
|---|---|
| Mutex | 标准库 `std::mutex`；在常见 Linux/glibc 实现中，无竞争时可在用户态完成同步，竞争时可能通过 Futex 阻塞或唤醒线程 |
| TAS | 反复执行 `atomic_flag::test_and_set()` 直到成功 |
| TTAS | RMW 失败后，通过 `atomic_flag::test()` 只读轮询，再尝试 RMW |
| TTAS + PAUSE | 在 TTAS 的只读轮询中加入 x86 `_mm_pause()` |

自旋锁使用默认的 `std::memory_order_seq_cst`，不在本轮优化内存序。三种自旋锁均提供 `lock()` 和 `unlock()`，与 `std::lock_guard` 配合使用。

## 2. Benchmark 设计

- `spinlock.hpp`：自旋锁实现。
- `main.cpp`：参数解析、工作负载、线程管理、计时和结果检查。

每个 Worker 执行分配给自己的固定次数的操作，所有 Worker 共享一把锁和一个计数器。`burn()` 模拟计算，状态为线程私有的整数。

```cpp
burn(x,outside);
{
    std::lock_guard guard(lock);
    count++;
    burn(x,inside);
}
```

总操作次数固定，按 Worker 数量分配，余数分给部分 Worker。通过起止 `std::barrier` 的 completion function 记录时间，主要覆盖工作循环及屏障相关开销，不包含线程创建和最终 join 的全部成本。锁与计数器分别按 64 字节对齐，在本机缓存行大小为 64 字节的条件下避免它们落在同一缓存行，但仍有真实共享（True Sharing）。

最终检查 `count==total`，并输出各 Worker 的计算状态异或所得的 checksum，作为基础正确性检查；不同 Worker 数量的 checksum 不要求一致。此检查不能证明不存在所有并发错误。

- `elapsed`：Benchmark 内部经过时间。
- `ns/op`：内部经过时间 / 总操作次数，即整体吞吐量的倒数，**不是单次加锁延迟或持锁时间**。
- `throughput`：总操作次数 / 内部经过时间，单位 Mops/s。

## 3. 实验环境与复现

历史测量平台：Intel Core i9-14900HX（8 P-Core、16 E-Core，24 物理核心、32 逻辑 CPU）、Arch Linux、x86-64、单 NUMA 节点、36 MiB L3 Cache。使用 g++、C++20、`-O2`；当时未完整保存编译器、glibc 和内核的具体版本。

在原测量机器上，CPU 2、3 为同一 P-Core 的 SMT sibling，CPU 2、4、6、8 属于不同 P-Core。其他机器应先检查拓扑，替换命令中的 CPU 编号：

```bash
lscpu
lscpu -e=CPU,CORE,SOCKET,NODE,ONLINE
g++ --version
ldd --version
uname -r
```

从仓库根目录进入 `lab01`，编译并执行：

```bash
cd lab01
g++ -std=c++20 -O2 -g -Wall -Wextra -pthread main.cpp -o bench
```

```text
./bench <mode> <threads> <total> [inside] [outside]
```

| 参数 | 含义 |
|---|---|
| `mode` | `mutex` / `tas` / `ttas` / `pause` |
| `threads` | Worker 数量 |
| `total` | 所有 Worker 的总操作次数 |
| `inside` | 每次操作的临界区内计算轮数，默认 0 |
| `outside` | 每次操作的临界区外计算轮数，默认 0 |

基础检查：

```bash
for mode in mutex tas ttas pause; do
    ./bench "$mode" 2 100001 8 4
done
```

历史测试的四种锁均得到 `ops=100001`、`checksum=14341859407196761759`。文件拆分后应再次执行以确认行为一致。

辅助工具为 `taskset`、`timeout`、`hyperfine`、`perf`、`strace` 和 GNU Time（`/usr/bin/time`，Arch 软件包 `time`）。以下复现命令使用 Bash。`taskset` 限制的是允许执行的 CPU 集合，并不保证每个 Worker 固定在不同 CPU 上。

## 4. 实验结果与分析

除特别说明外，表格均为三次常规测量的中位数，单位 ns/op（越低越好）。复现时不要求数值完全一致。

### 4.1 单线程无竞争

单 Worker，CPU 2，总操作次数 1000 万，`inside=outside=0`。

```bash
for mode in mutex tas ttas pause; do
    taskset -c 2 ./bench "$mode" 1 10000000 0 0
done

hyperfine --warmup 3 --runs 10 \
    'taskset -c 2 ./bench mutex 1 10000000 0 0' \
    'taskset -c 2 ./bench tas   1 10000000 0 0' \
    'taskset -c 2 ./bench ttas  1 10000000 0 0' \
    'taskset -c 2 ./bench pause 1 10000000 0 0'

for mode in mutex tas; do
    strace -f -e trace=futex taskset -c 2 ./bench "$mode" 1 10000000 0 0
done
```

| 指标 | Mutex | TAS | TTAS | PAUSE |
|---|---:|---:|---:|---:|
| 单次 ns/op | 10.064 | 7.985 | 7.988 | 7.980 |
| hyperfine mean (ms) | 101.8 | 78.7 | 78.1 | 77.2 |
| hyperfine stddev (ms) | 3.4 | 1.6 | 2.2 | 0.4 |

无竞争时三种自旋锁的核心执行路径基本一致，TTAS 的只读轮询与 PAUSE 不会执行。Mutex 也可以通过用户态原子操作完成加锁和解锁（Fast Path）。历史 strace 中 Mutex 和 TAS 各出现 4 次 Futex 调用，调用模式近似，支持无竞争锁操作无需反复进入内核的解释。Barrier、join 和库初始化也可能产生 Futex 调用。

hyperfine 测量整个进程的 Wall Time，不能与内部计时直接混同。

### 4.2 多核竞争

固定总操作次数 200 万，`inside=outside=0`，分别允许 1、2、4、8 个 Worker 使用相同数量的独立 P-Core。

```bash
for pair in 1:2 2:2,4 4:2,4,6,8 8:0,2,4,6,8,10,12,14; do
    n=${pair%%:*}
    cpus=${pair#*:}
    for mode in mutex tas ttas pause; do
        for i in {1..3}; do
            taskset -c "$cpus" ./bench "$mode" "$n" 2000000 0 0
        done
    done
done
```

| Worker | Mutex | TAS | TTAS | PAUSE |
|---:|---:|---:|---:|---:|
| 1 | 9.82 | 8.15 | 8.44 | 8.07 |
| 2 | 36.07 | 24.99 | 25.63 | 24.26 |
| 4 | 58.73 | 45.30 | 43.83 | 31.39 |
| 8 | 61.58 | 109.67 | 58.64 | 56.29 |

共享计数器更新必须串行执行，增加 Worker 未带来有效业务并行，反而降低了整体吞吐量。8 Worker 时 TTAS 吞吐量约为 TAS 的 1.87 倍，符合 TTAS 通过只读轮询减少无效 RMW 和缓存一致性竞争的预期。实际 Cache Line 转移次数尚未直接测量。

四 Worker 的辅助测量：

```bash
for mode in mutex tas ttas pause; do
    taskset -c 2,4,6,8 perf stat -r 5 \
        -e task-clock,context-switches,cpu-migrations \
        -e cpu_core/cycles/,cpu_core/instructions/ \
        ./bench "$mode" 4 2000000 0 0
    taskset -c 2,4,6,8 strace -f -c -e trace=futex \
        ./bench "$mode" 4 100000 0 0
done
```

`cpu_core` 是本机混合架构的 P-Core PMU 名称，其他机器需根据 `perf list` 调整。

| 指标 | Mutex | TAS | TTAS | PAUSE |
|---|---:|---:|---:|---:|
| Wall Time (ms, perf 5 次平均) | 86.37 | 92.66 | 73.94 | 78.02 |
| 用户态 cycles (百万) | 455.02 | 1637.93 | 1116.34 | 1320.86 |
| 用户态 instructions (百万) | 175.78 | 78.30 | 988.62 | 55.55 |
| Futex 调用次数（另一次 strace） | 183 | 16 | 11 | 10 |

TTAS 执行了比 TAS 更多的指令，却消耗了较少的用户态 CPU 周期。PAUSE 显著减少退休指令数，但并不保证提升吞吐量。Mutex 产生更多 Futex 调用，符合其竞争慢速路径的设计。

历史 perf 输出带 `:u`，仅统计用户态，不能将其上下文切换零值解释为没有调度，也不能直接比较各锁的全部 CPU 周期成本。strace 会改变执行时序，且 Futex 调用不等于实际休眠次数；辅助测量不得用于直接比较原生耗时。

### 4.3 CPU 拓扑与线程调度

总操作次数 50 万，`outside=0`，分别测试 `inside=0` 和 `32`。

```bash
for inside in 0 32; do
    for pair in 2:2,4 2:2,3 2:2 4:2,4; do
        n=${pair%%:*}
        cpus=${pair#*:}
        for mode in mutex tas ttas pause; do
            for i in {1..3}; do
                timeout 20s taskset -c "$cpus" \
                    ./bench "$mode" "$n" 500000 "$inside" 0
            done
        done
    done
done
```

| 场景 | Worker | CPU 集合 |
|---|---:|---|
| 独立核心 | 2 | 2,4 |
| SMT | 2 | 2,3 |
| 单逻辑 CPU | 2 | 2 |
| 超额订阅 | 4 | 2,4 |

**inside=0**

| 场景 | Mutex | TAS | TTAS | PAUSE |
|---|---:|---:|---:|---:|
| 独立核心 | 31.22 | 31.63 | 18.00 | 24.10 |
| SMT | 34.60 | 19.21 | 8.05 | 7.73 |
| 单逻辑 CPU | 9.82 | 8.20 | 7.94 | 8.04 |
| 超额订阅 | 33.38 | 18.84 | 17.77 | 32.25 |

**inside=32**

| 场景 | Mutex | TAS | TTAS | PAUSE |
|---|---:|---:|---:|---:|
| 独立核心 | 92.89 | 42.67 | 45.52 | 41.66 |
| SMT | 139.61 | 41.42 | 36.25 | 35.33 |
| 单逻辑 CPU | 36.02 | 48.58 | 49.85 | 48.80 |
| 超额订阅 | 94.00 | 76.74 | 69.96 | 56.08 |

以下分析主要对应 `inside=32`：

- **独立核心：** Spinlock 明显快于 Mutex。短临界区适合自旋等待，持锁者通常能继续运行，而 Mutex 的竞争慢速路径可能带来额外的内核开销。
- **SMT：** Mutex 进一步恶化，而 Spinlock 有所改善。共享缓存可能减少跨物理核心通信；共享执行资源、锁交接行为及 Futex 路径也可能影响结果。具体原因尚未确认。
- **单逻辑 CPU：** Mutex 反超 Spinlock。没有跨核心缓存通信；持锁者被抢占时，自旋者可能占用其所需的 CPU 时间，而阻塞等待能够缓解这种问题。
- **超额订阅：** Mutex 中位数基本不变，三种 Spinlock 均变慢，但仍快于 Mutex。可能涉及持锁者被抢占、线程迁移和竞争模式变化；阻塞机制在 CPU 资源不足时更有价值。

使用 GNU Time 观察 CPU 时间与上下文切换：

```bash
for pair in 2:2,4 2:2,3 2:2 4:2,4; do
    n=${pair%%:*}
    cpus=${pair#*:}
    for mode in mutex pause; do
        timeout 20s taskset -c "$cpus" /usr/bin/time -f \
            'wall=%e user=%U sys=%S CPU=%P voluntary=%w involuntary=%c' \
            ./bench "$mode" "$n" 500000 32 0
    done
done
```

| 场景 | Mutex sys (ms) | Mutex 自愿/非自愿切换 | PAUSE sys (ms) | PAUSE 自愿/非自愿切换 |
|---|---:|---:|---:|---:|
| 独立核心 | 60 | 51 / 10 | 约 0 | 6 / 13 |
| SMT | 60 | 12 / 10 | 约 0 | 6 / 7 |
| 单逻辑 CPU | 约 0 | 6 / 16 | 约 0 | 3 / 19 |
| 超额订阅 | 30 | 60 / 33 | 约 0 | 7 / 25 |

该表为单次辅助测量，GNU Time 输出精度为 0.01 s，不能将约 0 理解为绝对没有开销。`sys` 是累计内核态 CPU 时间，不是线程休眠时间。上下文切换次数无法证明线程在持锁期间被抢占。超额订阅时内核态时间是否稳定减少，仍需验证。

### 4.4 临界区长度

四 Worker，CPU 集合 2,4,6,8，总操作次数 20 万，`outside=0`。

```bash
for inside in 0 32 128 512 1024; do
    for mode in mutex tas ttas pause; do
        for i in {1..3}; do
            taskset -c 2,4,6,8 ./bench "$mode" 4 200000 "$inside" 0
        done
    done
done
```

| inside | Mutex | TAS | TTAS | PAUSE |
|---:|---:|---:|---:|---:|
| 0 | 55.03 | 66.42 | 40.84 | 32.59 |
| 32 | 101.95 | 73.62 | 61.79 | 51.51 |
| 128 | 275.11 | 227.10 | 163.81 | 176.36 |
| 512 | 895.30 | 657.22 | 655.09 | 611.94 |
| 1024 | 1536.29 | 1350.56 | 1239.48 | 1206.90 |

随着临界区计算量增加，所有锁的绝对吞吐量均下降。PAUSE 相对 Mutex 的吞吐量倍数从约 1.69 增至 1.98（inside=32），随后下降至 1.27（inside=1024）。可能与 Slow Path 触发比例和同步开销占比变化有关，尚未直接验证。当前测试范围内未观察到 Mutex 反超 PAUSE，不能推断更长的临界区也一定如此。

### 4.5 缩小临界区

保持 `inside+outside=128`，总操作次数 100 万，对比单 Worker 和四 Worker。

```bash
for inside in 128 96 64 32 8 0; do
    outside=$((128-inside))
    for mode in mutex tas ttas pause; do
        for pair in 1:2 4:2,4,6,8; do
            n=${pair%%:*}
            cpus=${pair#*:}
            for i in {1..3}; do
                taskset -c "$cpus" ./bench "$mode" "$n" 1000000 "$inside" "$outside"
            done
        done
    done
done
```

四 Worker 耗时：

| inside / outside | Mutex | TAS | TTAS | PAUSE |
|---|---:|---:|---:|---:|
| 128 / 0 | 271.06 | 193.89 | 148.37 | 147.22 |
| 96 / 32 | 254.43 | 231.85 | 193.31 | 184.37 |
| 64 / 64 | 187.28 | 217.96 | 180.00 | 142.05 |
| 32 / 96 | 140.33 | 166.45 | 125.95 | 129.50 |
| 8 / 120 | 97.64 | 151.87 | 135.03 | 76.53 |
| 0 / 128 | 61.09 | 87.11 | 81.67 | 72.52 |

四 Worker 的实际并行加速比 `S(4)=T1/T4`（相同锁、相同总工作量，各取中位数）：

| inside / outside | Mutex | TAS | TTAS | PAUSE |
|---|---:|---:|---:|---:|
| 128 / 0 | 0.51 | 0.71 | 0.94 | 0.94 |
| 96 / 32 | 0.55 | 0.60 | 0.72 | 0.75 |
| 64 / 64 | 0.74 | 0.64 | 0.77 | 0.98 |
| 32 / 96 | 0.99 | 0.83 | 1.13 | 1.07 |
| 8 / 120 | 1.43 | 0.92 | 1.03 | 1.81 |
| 0 / 128 | 2.28 | 1.59 | 1.70 | 1.91 |

将计算全部移出临界区后，四 Worker 的 Mutex 吞吐量提高约 4.44 倍，PAUSE 提高约 2.03 倍；这是同样四 Worker 下的设计改进比，不是四核并行加速比。

结果符合 Amdahl's Law 的基本思想，但计算轮数比例不等于实际串行时间比例。即使 `inside=0`，每次操作仍有共享计数器和锁开销，实际四核加速比低于 4。部分中间配置出现非单调变化，可能涉及竞争模式变化和测量波动。不能认为缩短临界区必然在每一步提高性能。

## 5. 总结

- Mutex 无竞争时可在用户态完成同步；发生竞争后可能通过 Futex 等机制处理等待和唤醒。Slow Path 不一定发生实际阻塞。
- TAS 的持续 RMW 在多核竞争下可能产生较大的缓存一致性开销；TTAS 通过只读轮询降低不必要的 RMW，PAUSE 不保证提高吞吐量。
- 自旋锁的性能不仅取决于临界区长度，也取决于持锁者能否持续获得 CPU 执行时间。CPU 资源不足时，阻塞等待的价值可能提高。
- 在不破坏数据依赖和共享状态不变量的前提下，减少共享状态、缩小临界区、线程私有状态及批量更新，通常比单纯优化锁实现更值得优先考虑。
- 性能机制具有一定普适性，具体性能排名和数值依赖处理器、调度策略、编译器、标准库实现和工作负载，不可直接推广。

## 6. 实验局限性与后续验证

- 基线只设置进程 CPU affinity mask，未逐 Worker 绑核，也未严格控制频率、温度、背景任务或测试顺序；部分多线程测试波动较大。
- 尚未直接测量锁获取/交接次数、Cache Line 一致性事件和持锁期间的调度 Trace。当前对 SMT、超额订阅和临界区长度效应的解释主要为假设。
- 目前仅测量整体吞吐量，没有采集锁等待、持锁时间和 P99/P999 延迟分布，也没有测量实际功耗或公平性。
- 默认 seq_cst 的自旋锁与标准库 Mutex 并非同一内存序实现；内存序优化留待 Memory Model 阶段。
- `_mm_pause()` 和 `burn()` 使用的平台相关实现限制了可移植性，尚未跨架构验证。
- 尚未保存独立的历史原始日志文件与完整版本信息；本 README 中的历史表格不能替代完整原始数据。

后续优先改进测量条件，并针对持锁线程被抢占、TAS/TTAS 缓存竞争、Mutex Slow Path 三个假设进行少量独立对照实验。具体方案及结论待实际测量后补充。