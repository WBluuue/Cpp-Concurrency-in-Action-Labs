#include "common.hpp"
#include <array>
#include <atomic>
#include <barrier>
#include <cstdint>
#include <iostream>
#include <string>
#include <thread>

using namespace std;
using enum memory_order;

enum class Mode{Relaxed,AcqRel,AcqRelFence,SCFence,SC};

struct State
{
    alignas(64) atomic<int> x{0};
    alignas(64) atomic<int> y{0};
    alignas(64) int r1=0;
    alignas(64) int r2=0;
};

template<Mode M>
int operation(atomic<int>& mine,atomic<int>& other)
{
    if constexpr(M==Mode::AcqRel)
    {
        mine.store(1,release);
        return other.load(acquire);
    }
    else if constexpr(M==Mode::SC)
    {
        mine.store(1,seq_cst);
        return other.load(seq_cst);
    }
    else
    {
        mine.store(1,relaxed);
        if constexpr(M==Mode::AcqRelFence)
            atomic_thread_fence(acq_rel);
        else if constexpr(M==Mode::SCFence)
            atomic_thread_fence(seq_cst);
        return other.load(relaxed);
    }
}

template<Mode M>
void run(const char* name,uint64_t rounds,int cpu1,int cpu2)
{
    State s;
    barrier sync(3);
    array<uint64_t,4> counts{};
    thread a([&]
    {
        pin_to_cpu(cpu1);
        for(uint64_t i=0;i<rounds;++i)
        {
            sync.arrive_and_wait();
            s.r1=operation<M>(s.x,s.y);
            sync.arrive_and_wait();
        }
    });
    thread b([&]
    {
        pin_to_cpu(cpu2);
        for(uint64_t i=0;i<rounds;++i)
        {
            sync.arrive_and_wait();
            s.r2=operation<M>(s.y,s.x);
            sync.arrive_and_wait();
        }
    });
    for(uint64_t i=0;i<rounds;++i)
    {
        s.x.store(0,relaxed);
        s.y.store(0,relaxed);
        sync.arrive_and_wait();
        sync.arrive_and_wait();
        ++counts[2*s.r1+s.r2];
    }
    a.join();
    b.join();
    cout<<name<<": (0,0)="<<counts[0]<<" (0,1)="<<counts[1]
        <<" (1,0)="<<counts[2]<<" (1,1)="<<counts[3]<<'\n';
    if constexpr(M==Mode::SC||M==Mode::SCFence)
        if(counts[0]){cerr<<"Forbidden outcome!\n";abort();}
}

int main(int argc,char** argv)
{
    if(argc!=4)
    {
        cerr<<"Usage: "<<argv[0]<<" ROUNDS CPU1 CPU2\n";
        return 1;
    }
    auto rounds=stoull(argv[1]);
    int cpu1=stoi(argv[2]),cpu2=stoi(argv[3]);
    if(!rounds||cpu1==cpu2)return 1;
    run<Mode::Relaxed>("relaxed",rounds,cpu1,cpu2);
    run<Mode::AcqRel>("release/acquire",rounds,cpu1,cpu2);
    run<Mode::AcqRelFence>("acq_rel fence",rounds,cpu1,cpu2);
    run<Mode::SCFence>("seq_cst fence",rounds,cpu1,cpu2);
    run<Mode::SC>("seq_cst",rounds,cpu1,cpu2);
}
