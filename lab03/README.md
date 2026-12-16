# Lab03 — Atomic Operations & Memory Ordering

本实验配合《C++ Concurrency in Action》Ch5 和《A Primer on Memory Consistency and Cache Coherence》Ch2–5，研究 C++ 原子操作、x86-TSO、Store Buffering 以及共享原子变量的性能。

实验定位为教学与原理验证，不追求完整 Benchmark 框架，也不将测量结果视为 C++ 标准的证明。

## 1. Environment

- Linux x86-64，GCC 16.2.1（20260810），C++20。
- 汇编分析：`-O2 -S -masm=intel`；Benchmark：CMake Release 构建。
- 工作线程使用 `pthread_setaffinity_np()` 分别绑定逻辑 CPU。
- 测试拓扑：CPU 2（单线程）、2/3（SMT）、2/4（双独立核心）、2/4/6/8（四核心配置）。CPU 2/4/6/8 的实际物理核心及核心类型应以本机 `lscpu` 输出为准；本报告未收到该输出。

## 2. Reproduction

在 `lab03/` 目录下执行：

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
lscpu -e=CPU,CORE,SOCKET,ONLINE
```

### Assembly

```bash
g++ -std=c++20 -O2 -S -masm=intel assembly.cpp -o build/assembly.s
cat build/assembly.s
```

### Atomic Counter

```bash
./build/atomic_counter all 100000 2 4

for i in {1..5}
do
    echo "===== Run $i ====="
    echo "Single Thread"
    ./build/atomic_counter all 4000000 2
    echo "SMT"
    ./build/atomic_counter all 4000000 2 3
    echo "Two Physical Cores"
    ./build/atomic_counter all 4000000 2 4
    echo "Four Physical Cores"
    ./build/atomic_counter all 4000000 2 4 6 8
done | tee build/counter_results.txt
```

### Perf

```bash
for mode in mutex add-relaxed cas-relaxed
do
    echo "===== $mode ====="
    perf stat -r 5 \
        -e cycles,instructions,cache-references,cache-misses,context-switches,cpu-migrations \
        ./build/atomic_counter "$mode" 10000000 2 4
done
```

### Store Buffering

```bash
./build/store_buffering 10000 2 4
./build/store_buffering 1000000 2 4 | tee build/sb_physical.txt
./build/store_buffering 1000000 2 3 | tee build/sb_smt.txt
```

在不同机器上需要根据 CPU 拓扑及进程允许的 CPU 集合修改绑核编号。

## 3. Assembly Analysis

GCC 16.2.1 的实际汇编结果：

| Operation | relaxed | acquire/release/acq_rel | seq_cst |
|---|---|---|---|
| Load | mov | mov | mov |
| Store | mov | mov | xchg (memory operand) |
| FetchAdd | lock xadd | lock xadd | lock xadd |
| CAS | lock cmpxchg | lock cmpxchg | lock cmpxchg |
| Fence | Not tested | No extra instruction | lock or |

- x86-TSO 对普通 WB 可缓存内存已经提供 acquire Load 和 release Store 需要的硬件顺序保证，编译器仍需满足 C++ 同步语义。
- GCC 在本次实验中通过内存操作数 `xchg` 实现 SC Store，通过 `lock or QWORD PTR [rsp],0` 实现 SC Fence；二者提供更强的硬件排序能力，包括 Store-Load。
- `lock xadd` 与 `lock cmpxchg` 在本次测试的不同内存序下相同，但 C++ 语言语义仍然不同。
- CAS 失败时，`cmpxchg` 返回观察到的值，生成的代码将其写回 expected。
- 汇编实验的 FetchAdd 返回旧值，而 Counter 实验忽略返回值，因此不能断言 Counter 中也一定生成 `lock xadd`；编译器可能选择 `lock add` 等等价指令。

## 4. Atomic Counter

六种实现：Mutex、FetchAdd relaxed/acq_rel/seq_cst、CAS Loop relaxed/seq_cst。

固定总操作次数 4,000,000，分配给各工作线程。Barrier 协调开始和结束并记录时间，Join 后验证结果。所有正式测试均通过正确性检查。

### Results

五次正式测试中位数（ns/op，越低越好）：

| Counter | Single | SMT | 2 physical | 4 CPU config |
|---|---:|---:|---:|---:|
| Mutex | 9.62 | 29.90 | 37.16 | 50.81 |
| Add relaxed | 3.27 | 4.34 | 6.93 | 7.65 |
| Add acq_rel | 3.28 | 4.17 | 6.90 | 7.73 |
| Add seq_cst | 3.27 | 4.49 | 6.89 | 7.63 |
| CAS relaxed | 5.80 | 8.58 | 13.37 | 15.80 |
| CAS seq_cst | 5.85 | 8.56 | 12.90 | 15.46 |

代表性吞吐量（五轮中位数，Mops/s）：

| Counter | Single | SMT | 2 physical | 4 CPU config |
|---|---:|---:|---:|---:|
| Mutex | 104.00 | 33.44 | 26.91 | 19.68 |
| Add relaxed | 305.76 | 230.50 | 144.23 | 130.69 |
| CAS relaxed | 172.46 | 116.54 | 74.77 | 63.29 |

### Analysis

- 三种 FetchAdd 及两种 CAS 内存序的性能没有显示稳定的强弱差异。结合汇编分析，x86 Locked RMW 本身具有较强硬件排序能力；本实验的独立周围操作很少，弱内存序的优化空间有限。
- CAS Loop 比 FetchAdd 慢约 1.77–2.07 倍，可能源于额外读取、比较、循环以及竞争下的失败重试。本实验未统计 CAS 失败率。
- 所有线程修改同一个原子对象，存在 True Sharing。跨物理核心的缓存行所有权竞争是吞吐量下降的合理解释，但未直接测量所有权转移次数。
- SMT 下吞吐量高于双独立核心，可能受共享缓存资源及较低跨核心一致性通信成本影响；仍存在执行资源争用。
- Mutex 在这个极短临界区的共享计数场景中最慢，但该结论不能推广到复杂临界区或其他负载。
- `ns/op` 为总墙钟执行时间除以总操作次数，是聚合吞吐量的倒数，而非单次操作 latency。

## 5. Perf Analysis

CPU 2/4，固定总计数 10,000,000，`perf stat -r 5`。

| Metric | Mutex | Add relaxed | CAS relaxed |
|---|---:|---:|---:|
| Median ns/op | 37.15 | 7.17 | 12.30 |
| Mean process elapsed (s) | 0.384869 | 0.076366 | 0.139982 |
| cpu_core cycles/u | 1,996,158,530 | 753,016,582 | 1,523,629,062 |
| cpu_core instructions/u | 794,692,393 | 50,511,562 | 89,503,149 |
| cpu_core cache-references/u | 6,644,739 | 1,915,447 | 4,037,948 |
| cpu_core cache-misses/u | 2,455 | 1,643 | 5,116 |

- Mutex 的用户态指令数远大于 FetchAdd；CAS 的指令及周期数也高于 FetchAdd，符合更复杂的执行路径。
- 机器输出了混合架构 `cpu_core` 和 `cpu_atom` 两组计数，本表只列 `cpu_core`，不能将它视为整个进程的完整 PMU 计数。Perf 进程级指标也包含实验框架开销，而内部 ns/op 主要计量工作阶段。
- `context-switches:u` 与 `cpu-migrations:u` 均输出 0；由于当前采集范围与事件过滤方式，不能据此断言没有调度、阻塞或迁移，更不能排除 futex 慢路径。
- 普通 `cache-misses` 不等同于缓存行所有权转移或 CAS 失败次数；CAS 的 cache-misses 相对波动为 ±62.83%，不宜做强定量推断。

## 6. Store Buffering Litmus Test

```cpp
// Initial: x=0,y=0, both atomic
// Thread 1
x.store(1,store_order);
// Optional fence
r1=y.load(load_order);

// Thread 2
y.store(1,store_order);
// Optional fence
r2=x.load(load_order);
```

两个常驻工作线程与主线程使用 Barrier 协调每轮开始和结束。主线程在开始前重置 x、y，结束后统计结果。测试操作之间不插入框架同步；变量以 64 字节对齐隔离。每种模式 1,000,000 轮，每种拓扑共 5,000,000 轮。

### CPU 2/4 — Independent Cores

| Mode | (0,0) | (0,1) | (1,0) | (1,1) | (0,0) rate |
|---|---:|---:|---:|---:|---:|
| relaxed | 337097 | 370655 | 291925 | 323 | 33.7097% |
| release/acquire | 480493 | 258710 | 260508 | 289 | 48.0493% |
| acq_rel fence | 204345 | 398530 | 392683 | 4442 | 20.4345% |
| seq_cst fence | 0 | 425608 | 423667 | 150725 | 0% |
| seq_cst | 0 | 456454 | 481985 | 61561 | 0% |

### CPU 2/3 — SMT

| Mode | (0,0) | (0,1) | (1,0) | (1,1) | (0,0) rate |
|---|---:|---:|---:|---:|---:|
| relaxed | 3285 | 385633 | 362418 | 248664 | 0.3285% |
| release/acquire | 1249 | 413688 | 334604 | 250459 | 0.1249% |
| acq_rel fence | 1755 | 369468 | 368864 | 259913 | 0.1755% |
| seq_cst fence | 0 | 223721 | 126163 | 650116 | 0% |
| seq_cst | 0 | 321962 | 237706 | 440332 | 0% |

### Analysis

- C++ relaxed、release/acquire、relaxed 加 acq_rel Fence 均允许 (0,0)。C++ 全 SC 原子访问，以及每个线程在 relaxed Store/Load 之间插入 SC Fence，均禁止 (0,0)。实际结果与这些规则一致。
- C++ 层面：两个 acquire 若均读取初始化值，则没有读取对方 release 的值或相应 release sequence 的值，不能建立所需的 SW/HB；同对象的 write-read coherence 不强制这两个 Load 读取对方的 Store。
- ISA 层面：x86-TSO 允许不同地址的 Store-Load 重排序。两个写入可以先进入各自的 Store Buffer，而 Load 在对方写入全局可见前取得旧值。
- SC Fence 或 Locked SC Store 提供相应的更强硬件排序；本次两个 SC 模式均未观测到全 0。这是符合规范的实验结果，不是靠有限样本证明规范。
- SMT 同样出现全 0，说明共享物理核心并不消除逻辑线程间的 Store Buffering。SMT 中全 0 比独立核心少很多，可能与共享缓存、写入传播时间和工作线程相对启动时机有关；实验未直接测量这些因素。
- 弱内存序三组全 0 的频率不同并不能说明 acquire/release 比 relaxed 更弱，也不能证明 acq_rel Fence 提供了额外的 Store-Load 约束。模式固定执行顺序、缓存状态、调度、Barrier 等都会影响分布。

## 7. Conclusion

1. C++ Memory Order、编译器生成的指令和 ISA Memory Model 是不同抽象层次；相同汇编不代表相同语言语义。
2. Atomicity 与 Memory Ordering 是不同属性；原子操作不必然建立跨线程同步。
3. acquire/release 的同步取决于 Reads-from 等条件，而非内存序标签本身。x86-TSO 仍允许 Store-Load 重排序。
4. 全局共享 RMW 存在扩展性瓶颈；减少共享写入通常比仅调整内存序更值得考虑。
5. 实际测量与理论保证必须分开：观测到合法弱序结果能够展示现象，未观测到结果不等于它被禁止。

本实验完成了 CIA Ch5 阶段计划中的汇编分析、Atomic Counter 和 Store Buffering；Message Passing、Release Sequence 的独立实验留待后续并发数据结构实践，不再扩展 Lab03。
