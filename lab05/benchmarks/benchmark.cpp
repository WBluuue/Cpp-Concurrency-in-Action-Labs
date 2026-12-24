#include "hazard_pointer.hpp"
#include "reclaim_metrics.hpp"
#ifdef BENCH_CAS
namespace bench {
inline thread_local std::size_t cas_attempts=0,cas_failures=0;
inline bool record_cas(bool ok) {
    ++cas_attempts;
    if (!ok) ++cas_failures;
    return ok;
}
}
#include <MPMC_queue.hpp>
#else
#include <hazard_queue.hpp>
#include <retired_treiber_stack.hpp>
#include "mutex_stack.hpp"
#include "single_lock_queue.hpp"
#ifndef BENCH_RECLAIM_ONLY
#include "treiber_stack.hpp"
#include "two_lock_queue.hpp"
#include "michael_scott_queue.hpp"
#include "mutex_ring_queue.hpp"
#include "lock_free_SPSC_queue.hpp"
#include "padded_spsc.hpp"
#include "cache_lineup_queue.hpp"
#include "MPMC_queue.hpp"
#endif
#endif

#include <algorithm>
#include <array>
#include <barrier>
#include <bit>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <pthread.h>
#include <sched.h>
#include <stdexcept>
#include <string_view>
#include <sys/resource.h>
#include <thread>
#include <type_traits>
#include <vector>
#ifdef __GLIBC__
#include <malloc.h>
#endif

namespace {
using bench::Clock;
using u64=std::uint64_t;

long long ns(Clock::time_point a,Clock::time_point b) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(b-a).count();
}
void require(bool ok,const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}
template<class T> T number(std::string_view s) {
    T value{};
    auto [end,error]=std::from_chars(s.data(),s.data()+s.size(),value);
    require(error==std::errc{} && end==s.data()+s.size(),"invalid numeric argument");
    return value;
}
void pin(int cpu) {
    if (cpu==-1) return;
    cpu_set_t mask;
    CPU_ZERO(&mask);
    CPU_SET(cpu,&mask);
    if (pthread_setaffinity_np(pthread_self(),sizeof(mask),&mask) ||
        pthread_getaffinity_np(pthread_self(),sizeof(mask),&mask) ||
        CPU_COUNT(&mask)!=1 || !CPU_ISSET(cpu,&mask) || sched_getcpu()!=cpu) {
        std::cerr<<"worker affinity failed on CPU "<<cpu<<'\n';
        std::abort();
    }
}

struct Config {
    std::string_view impl,mode,samples,trace;
    std::size_t items,p,c,capacity,batch,payload;
    std::vector<int> cpus;
};

bool ring(std::string_view name) { return name.ends_with("_ring") || name.ends_with("_spsc"); }

void validate(const Config& c) {
    const auto workers=c.p+c.c;
    require(c.items && c.items<(1ull<<31) && workers && workers<=32 && c.cpus.size()==workers,
            "invalid items or worker count");
    require((!c.p || c.items%c.p==0) && (!c.c || c.items%c.c==0),"items must divide among workers");
    const auto m=c.mode;
    require((m=="push" && c.p && !c.c) || (m=="pop" && c.c && !c.p) ||
            (m=="transfer" && c.p && c.c) || (m=="mix" && c.p && !c.c) ||
            (m=="burst" && c.p==1 && !c.c),"invalid mode and worker roles");
    require(c.batch && c.items%c.batch==0,"batch must divide items");
    if (m=="transfer") require(c.batch%c.p==0 && c.batch%c.c==0,"wave must divide among roles");
    if (c.impl=="treiber" || c.impl=="michael_scott")
        require(m=="push" || workers==1,"unsafe concurrent reclamation workload");
    if (c.impl.ends_with("_spsc"))
        require((m=="transfer" && c.p==1 && c.c==1) || workers==1,"SPSC workload requires exclusive roles");
    if (ring(c.impl)) {
        require(c.capacity>=2 && std::has_single_bit(c.capacity),"use a power-of-two capacity >= 2");
        if (m=="push" || m=="pop") require(c.capacity>=c.items,"ring must fit the pure operation workload");
        if (m=="burst") require(c.capacity>=c.batch,"ring must fit the whole serial burst");
        if (m=="mix") require(c.capacity>=workers,"ring must fit outstanding mixed operations");
    }
    require(c.payload==8 || c.payload==64 || c.payload==256,"unsupported payload size");
    for (auto cpu:c.cpus) require(cpu>=-1 && cpu<CPU_SETSIZE,"invalid CPU number");
}

template<std::size_t Size> struct Payload {
    std::array<u64,Size/sizeof(u64)> words;
};
constexpr u64 pattern=0x9e3779b97f4a7c15ull;
template<class T> T make_payload(u64 id) {
    T value{};
    for (std::size_t i=0;i<value.words.size();++i) value.words[i]=id^(pattern*i);
    return value;
}
template<class T> u64 verify_payload(const T& value) {
    const auto id=value.words.front();
    for (std::size_t i=1;i<value.words.size();++i)
        if (value.words[i]!=(id^(pattern*i))) return ~u64{0};
    return id;
}
template<class Q,class T> bool push(Q& q,T value) {
    if constexpr (requires { q.try_push(std::move(value)); })
        return q.try_push(std::move(value));
    else { q.push(std::move(value)); return true; }
}

struct Sample { char operation,kind; long long duration; };
struct Trace {
    long long duration,scan_ns;
    std::size_t before,after,retired,reclaimed;
};
constexpr std::size_t failure_limit=8192;
struct Result {
    std::vector<u64> values;
    std::vector<Sample> samples,failures;
    std::vector<Trace> trace;
    std::size_t pushes=0, push_fail=0, pop_fail=0;
    long voluntary=0,involuntary=0;
    int first_cpu=-1,last_cpu=-1;
#ifdef BENCH_CAS
    std::size_t cas_attempts=0,cas_failures=0;
#endif
    bench::ReclaimMetrics metric;
    u64 rng=0x1234567812345678ull;
    void failed(char op,long long duration) {
        const auto count=push_fail+pop_fail;
        if (failures.size()<failure_limit) failures.push_back({op,'f',duration});
        else {
            rng^=rng<<13; rng^=rng>>7; rng^=rng<<17;
            if (auto index=rng%count; index<failure_limit) failures[index]={op,'f',duration};
        }
    }
};

template<bool Latency,class Q,class T>
void produce(Q& q,Result& r,u64 id) {
    Clock::time_point first;
    if constexpr (Latency) first=Clock::now();
    auto value=make_payload<T>(id);
    while (true) {
        Clock::time_point call;
        if constexpr (Latency) call=Clock::now();
        const bool success=push(q,value);
        if constexpr (Latency) {
            const auto end=Clock::now();
            if (success) {
                r.samples.push_back({'p','s',ns(call,end)});
                r.samples.push_back({'p','r',ns(first,end)});
            } else { ++r.push_fail; r.failed('p',ns(call,end)); }
        } else if (!success) ++r.push_fail;
        if (success) { ++r.pushes; return; }
        std::this_thread::yield();
    }
}

template<bool Latency,class Q>
void consume(Q& q,Result& r,bool trace) {
    Clock::time_point first;
    if constexpr (Latency) first=Clock::now();
    while (true) {
        Clock::time_point call;
        std::size_t prev_scans=0;
        if constexpr (Latency) call=Clock::now();
        if (trace) { call=Clock::now(); prev_scans=bench::reclaim.scans; }
        auto value=q.try_pop();
        if constexpr (Latency) {
            const auto end=Clock::now();
            if (value) {
                r.samples.push_back({'c','s',ns(call,end)});
                r.samples.push_back({'c','r',ns(first,end)});
            } else { ++r.pop_fail; r.failed('c',ns(call,end)); }
        } else if (!value) ++r.pop_fail;
        if (value) {
            if (trace) {
                const auto& m=bench::reclaim;
                const bool scanned=m.scans!=prev_scans;
                r.trace.push_back({ns(call,Clock::now()),scanned?m.scan_ns:0,
                                   scanned?m.before:0,scanned?m.after:0,m.retired,m.reclaimed});
            }
            r.values.push_back(verify_payload(*value));
            return;
        }
        std::this_thread::yield();
    }
}

template<class T> struct MpmcSlotLayout { std::atomic<std::size_t> seq; std::optional<T> value; };
template<class T> struct StackNodeLayout { T value; void* next; };
template<class T> struct LinkedNodeLayout { std::optional<T> value; void* next; };

template<bool Latency,class Q,class T>
void execute(const Config& c) {
    auto container=[&] {
        if constexpr (std::is_constructible_v<Q,std::size_t>) return std::make_unique<Q>(c.capacity);
        else return std::make_unique<Q>();
    }();
    auto& queue=*container;
    const bool push_only=c.mode=="push", pop_only=c.mode=="pop";
    const bool split=c.mode=="transfer", burst=c.mode=="burst";
    const bool traced=c.trace!="-";
    const std::size_t prefill=pop_only?c.items:0;
    for (u64 i=0;i<prefill;++i) require(push(queue,make_payload<T>(i)),"prefill failed");
    const auto workers=c.p+c.c;
    std::vector<Result> stats(workers);
    Clock::time_point begin,end;
    std::barrier start(static_cast<std::ptrdiff_t>(workers),[&]() noexcept { begin=Clock::now(); });
    std::barrier finish(static_cast<std::ptrdiff_t>(workers),[&]() noexcept { end=Clock::now(); });
    std::barrier phase(static_cast<std::ptrdiff_t>(workers));
    {
        std::vector<std::jthread> threads;
        threads.reserve(workers);
        for (std::size_t id=0;id<workers;++id) threads.emplace_back([&,id] {
            const bool producer=id<c.p;
            auto& r=stats[id];
            r.rng+=id;
            pin(c.cpus[id]);
            const auto count=c.items/(producer?c.p:c.c);
            if (!push_only && (!split || !producer)) r.values.reserve(count);
            if constexpr (Latency) {
                r.samples.reserve(4*count);
                r.failures.reserve(failure_limit);
            }
            if (traced) r.trace.reserve(count);
            if (c.impl=="retired_stack" || c.impl=="hazard_queue") (void)get_hazard_owner();
            r.first_cpu=sched_getcpu();
            rusage before{},after{};
            getrusage(RUSAGE_THREAD,&before);
            start.arrive_and_wait();
            std::size_t index=producer?id*count:0;
            if (push_only || (split && producer)) {
                const auto quota=split?c.batch/c.p:count;
                for (std::size_t i=0;i<count;i+=quota) {
                    for (std::size_t j=0;j<quota;++j) produce<Latency,Q,T>(queue,r,index++);
                    if (split) phase.arrive_and_wait();
                }
            } else if (pop_only || split) {
                const auto quota=split?c.batch/c.c:count;
                for (std::size_t i=0;i<count;i+=quota) {
                    for (std::size_t j=0;j<quota;++j) consume<Latency>(queue,r,traced);
                    if (split) phase.arrive_and_wait();
                }
            } else {
                const auto width=burst?c.batch:std::size_t{1};
                for (std::size_t i=0;i<count;i+=width) {
                    for (std::size_t j=0;j<width;++j) produce<Latency,Q,T>(queue,r,index++);
                    for (std::size_t j=0;j<width;++j) consume<Latency>(queue,r,traced);
                }
            }
            finish.arrive_and_wait();
            getrusage(RUSAGE_THREAD,&after);
            r.voluntary=after.ru_nvcsw-before.ru_nvcsw;
            r.involuntary=after.ru_nivcsw-before.ru_nivcsw;
            r.last_cpu=sched_getcpu();
#ifdef BENCH_TRACE
            r.metric=bench::reclaim;
#endif
#ifdef BENCH_CAS
            r.cas_attempts=bench::cas_attempts;
            r.cas_failures=bench::cas_failures;
#endif
        });
    }
    const auto validation_begin=Clock::now();
    std::vector<unsigned char> seen(c.items);
    auto check_value=[&](u64 id) {
        require(id<c.items && !seen[id],"corrupt, unexpected or duplicate item");
        seen[id]=1;
    };
    const bool stack=c.impl.ends_with("_stack") || c.impl=="treiber";
    auto check_serial_order=[&](u64 id,std::size_t i) {
        require(id==(stack?c.items-1-i:i),"wrong sequential drain order");
    };
    std::size_t pushed=0,popped=0,push_fail=0,pop_fail=0,retired=0,reclaimed=0,scans=0;
    long voluntary=0,involuntary=0;
    for (auto& r:stats) {
        pushed+=r.pushes; popped+=r.values.size(); push_fail+=r.push_fail; pop_fail+=r.pop_fail;
        voluntary+=r.voluntary; involuntary+=r.involuntary;
        retired+=r.metric.retired; reclaimed+=r.metric.reclaimed; scans+=r.metric.scans;
        for (auto id:r.values) check_value(id);
    }
    if (pop_only && workers==1)
        for (std::size_t i=0;i<c.items;++i) check_serial_order(stats[0].values[i],i);
    if (split && c.c==1 && !stack) {
        std::vector<std::size_t> expected(c.p);
        const auto quota=c.items/c.p;
        for (auto id:stats.back().values)
            require(id%quota==expected[id/quota]++,"producer order not preserved");
    }
    if (push_only) for (std::size_t i=0;i<c.items;++i) {
        auto value=queue.try_pop(); require(value.has_value(),"push validation drain short");
        const auto id=verify_payload(*value);
        check_value(id);
        if (workers==1) check_serial_order(id,i);
    }
    require(!queue.try_pop() && pushed==(pop_only?0:c.items) && popped==(push_only?0:c.items) &&
            std::all_of(seen.begin(),seen.end(),[](auto x){return x==1;}),"incorrect completed workload");
    const auto validation_end=Clock::now();
    long long free_before=-1,free_after=-1,arena_before=-1,arena_after=-1;
#ifdef __GLIBC__
    if (traced) {
        const auto snapshot=mallinfo2();
        free_before=snapshot.fordblks;
        arena_before=snapshot.arena;
    }
#endif
    const auto cleanup_begin=Clock::now();
    container.reset();
    const auto cleanup=ns(cleanup_begin,Clock::now());
#ifdef __GLIBC__
    if (traced) {
        const auto snapshot=mallinfo2();
        free_after=snapshot.fordblks;
        arena_after=snapshot.arena;
    }
#endif
#ifdef BENCH_TRACE
    require(bench::reclaim.cleaned==retired-reclaimed+bench::reclaim.retired-bench::reclaim.reclaimed,
            "retirement accounting failed");
#endif

    if constexpr (Latency) {
        std::ofstream out(std::string(c.samples),std::ios::out);
        require(bool(out),"could not open latency samples");
        for (std::size_t w=0;w<workers;++w) {
            for (const auto& x:stats[w].samples) out<<w<<','<<x.operation<<','<<x.kind<<','<<x.duration<<'\n';
            for (const auto& x:stats[w].failures) out<<w<<','<<x.operation<<','<<x.kind<<','<<x.duration<<'\n';
        }
        out.flush(); require(bool(out),"could not write latency samples");
    }
    if (traced) {
        std::ofstream out(std::string(c.trace),std::ios::out);
        require(bool(out),"could not open reclamation trace");
        for (std::size_t w=0;w<workers;++w) {
            const auto& r=stats[w];
            std::size_t i=0;
            for (const auto& t:r.trace) {
                ++i;
                const auto freed=t.retired?t.reclaimed:i;
                out<<w<<','<<r.metric.record<<','<<i<<','<<(prefill?prefill-i:0)<<','
                   <<t.duration<<','<<t.scan_ns<<','<<t.before<<','<<t.after<<','
                   <<t.retired<<','<<freed<<','<<t.retired-t.reclaimed<<'\n';
            }
        }
        out.flush(); require(bool(out),"could not write reclamation trace");
    }
    const auto node_bytes=c.impl.ends_with("stack") || c.impl=="treiber"?sizeof(StackNodeLayout<T>):
                          ring(c.impl)?0:sizeof(LinkedNodeLayout<T>);
    const auto slot_bytes=!ring(c.impl)?0:c.impl=="mpmc_ring"?sizeof(MpmcSlotLayout<T>):sizeof(std::optional<T>);
    std::cout<<ns(begin,end)<<','<<pushed<<','<<popped<<','<<push_fail<<','<<pop_fail<<','
             <<ns(validation_begin,validation_end)<<','<<cleanup<<','<<voluntary<<','<<involuntary<<','
             <<sizeof(Q)<<','<<slot_bytes<<','<<node_bytes<<','<<retired<<','<<reclaimed<<','<<scans<<','
             <<bench::reclaim.cleaned<<','<<bench::reclaim.retired-bench::reclaim.reclaimed<<','
             <<free_before<<','<<free_after<<','<<arena_before<<','<<arena_after<<',';
    for (std::size_t id=0;id<workers;++id)
        std::cout<<(id?";":"")<<stats[id].first_cpu<<':'<<stats[id].last_cpu;
#ifdef BENCH_CAS
    std::size_t attempts=0,failures=0;
    for (const auto& r:stats) { attempts+=r.cas_attempts; failures+=r.cas_failures; }
    require(attempts==pushed+popped+failures,"MPMC CAS accounting mismatch");
    std::cout<<','<<attempts<<','<<failures;
#endif
    std::cout<<'\n';
}

template<template<class> class Queue,class T>
void run(const Config& c) {
    if (c.samples=="-") execute<false,Queue<T>,T>(c);
    else execute<true,Queue<T>,T>(c);
}
template<std::size_t Size> void select(const Config& c) {
    using T=Payload<Size>;
    const auto impl=c.impl;
#ifdef BENCH_CAS
    if (impl=="mpmc_ring") run<MPMCQueue,T>(c);
#else
    if (impl=="retired_stack") run<RetiredTreiberStack,T>(c);
    else if (impl=="hazard_queue") run<HazardQueue,T>(c);
    else if (impl=="mutex_stack") run<MutexStack,T>(c);
    else if (impl=="single_queue") run<SingleLockQueue,T>(c);
#ifndef BENCH_RECLAIM_ONLY
    else if (impl=="treiber") run<TreiberStack,T>(c);
    else if (impl=="two_queue") run<TwoLockQueue,T>(c);
    else if (impl=="michael_scott") run<MichaelScottQueue,T>(c);
    else if (impl=="mutex_ring") run<MutexRingQueue,T>(c);
    else if (impl=="basic_spsc") run<SPSCRingQueue,T>(c);
    else if (impl=="padded_spsc") run<PaddedSPSC,T>(c);
    else if (impl=="cached_spsc") run<CacheLineUpQueue,T>(c);
    else if (impl=="mpmc_ring") run<MPMCQueue,T>(c);
#endif
#endif
    else throw std::runtime_error("unknown implementation for this binary");
}
}

int main(int argc,char** argv) {
    try {
        if (argc==2 && std::string_view(argv[1])=="clock") {
            std::vector<long long> values(100000);
            for (auto& x:values) { auto a=Clock::now(); x=ns(a,Clock::now()); }
            std::sort(values.begin(),values.end());
            std::cout<<"timer_pair_ns median="<<values[values.size()/2]<<" p95="<<values[95000]<<'\n';
            return 0;
        }
        require(argc>=12,"usage: impl mode items producers consumers capacity batch payload samples trace cpu...");
        Config c{argv[1],argv[2],argv[9],argv[10],number<std::size_t>(argv[3]),number<std::size_t>(argv[4]),
                 number<std::size_t>(argv[5]),number<std::size_t>(argv[6]),number<std::size_t>(argv[7]),
                 number<std::size_t>(argv[8]),{}};
        for (int i=11;i<argc;++i) c.cpus.push_back(number<int>(argv[i]));
        validate(c);
        if (c.payload==8) select<8>(c);
        else if (c.payload==64) select<64>(c);
        else select<256>(c);
    } catch (const std::exception& error) {
        std::cerr<<error.what()<<'\n';
        return 1;
    }
}
