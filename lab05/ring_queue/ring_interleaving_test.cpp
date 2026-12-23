#include <array>
#include <cstddef>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <latch>
#include <limits>
#include <string_view>
#include <thread>

#ifdef LAB05_TEST_MPMC_RING
namespace ring_hooks {
using Hook=std::function<void(std::size_t)>;
thread_local Hook before_push,before_pop;
thread_local bool watch_push=false,watch_pop=false;
thread_local unsigned iterations=0;

void before_push_cas(std::size_t position) { if (before_push) before_push(position); }
void before_pop_cas(std::size_t position) { if (before_pop) before_pop(position); }
void guard_iterations(std::size_t position,const char* operation) {
    if (++iterations>128) {
        std::cerr << operation << " repeatedly retried at logical position " << position
                  << " across the unsigned rollover\n";
        std::abort();
    }
}
void push_iteration(std::size_t position) { if (watch_push) guard_iterations(position,"push"); }
void pop_iteration(std::size_t position) { if (watch_pop) guard_iterations(position,"pop"); }
}
#include "instrumented_MPMCQueue.hpp"
#else
#include "instrumented_MutexRingQueue.hpp"
#include "instrumented_SPSCRingQueue.hpp"
#include "instrumented_CacheLineUpQueue.hpp"
#endif

namespace {
void check(bool ok,const char* expression,int line) {
    if (!ok) {
        std::cerr << "CHECK failed at line " << line << ": " << expression << '\n';
        std::abort();
    }
}
#define CHECK(x) check(static_cast<bool>(x),#x,__LINE__)

constexpr auto maximum=std::numeric_limits<std::size_t>::max();

template<template<class> class Queue>
void rollover() {
    for (std::size_t capacity:{1u,2u,4u,16u}) {
        Queue<int> q(capacity);
        q.seed_empty(maximum-1);
        CHECK(!q.try_pop());
        for (int round=0;round<5;++round) {
            for (std::size_t i=0;i<capacity;++i) CHECK(q.try_push(static_cast<int>(i)));
            CHECK(!q.try_push(-1));
            for (std::size_t i=0;i<capacity;++i) CHECK(q.try_pop()==static_cast<int>(i));
            CHECK(!q.try_pop());
        }
    }
}

#ifdef LAB05_TEST_MPMC_RING
using Queue=InstrumentedMPMCQueue<int>;

void push_cas_contention() {
    Queue q(2);
    std::latch ready(2),release(1);
    std::array<std::size_t,2> positions{};
    std::array<unsigned,2> attempts{};
    {
        std::array<std::jthread,2> threads;
        for (int i=0;i<2;++i) threads[i]=std::jthread([&,i] {
            ring_hooks::before_push=[&,i](std::size_t position) {
                if (++attempts[i]==1) {
                    positions[i]=position; ready.count_down(); release.wait();
                }
            };
            CHECK(q.try_push(i));
        });
        ready.wait();
        CHECK(positions[0]==0 && positions[1]==0);
        release.count_down();
    }
    CHECK(attempts[0]+attempts[1]>=3);
    auto a=q.try_pop(),b=q.try_pop();
    CHECK(a && b && *a!=*b && *a+*b==1);
    CHECK(!q.try_pop());
}

void pop_cas_contention() {
    Queue q(2);
    CHECK(q.try_push(0) && q.try_push(1));
    std::latch ready(2),release(1);
    std::array<std::size_t,2> positions{};
    std::array<unsigned,2> attempts{};
    std::array<int,2> received{};
    {
        std::array<std::jthread,2> threads;
        for (int i=0;i<2;++i) threads[i]=std::jthread([&,i] {
            ring_hooks::before_pop=[&,i](std::size_t position) {
                if (++attempts[i]==1) {
                    positions[i]=position; ready.count_down(); release.wait();
                }
            };
            auto item=q.try_pop(); CHECK(item); received[i]=*item;
        });
        ready.wait();
        CHECK(positions[0]==0 && positions[1]==0);
        release.count_down();
    }
    CHECK(attempts[0]+attempts[1]>=3);
    CHECK(received[0]!=received[1] && received[0]+received[1]==1);
    CHECK(!q.try_pop());
    CHECK(q.try_push(2) && q.try_pop()==2);
}

void rollover_full() {
    Queue q(2);
    q.seed_empty(maximum-1);
    CHECK(q.try_push(11)); CHECK(q.try_push(12));
    ring_hooks::iterations=0; ring_hooks::watch_push=true;
    CHECK(!q.try_push(13)); // full immediately after write wraps to zero
    ring_hooks::watch_push=false;
    CHECK(q.try_pop()==11); CHECK(q.try_pop()==12); CHECK(!q.try_pop());
}

void rollover_empty() {
    Queue q(2);
    q.seed_empty(maximum);
    ring_hooks::iterations=0; ring_hooks::watch_pop=true;
    CHECK(!q.try_pop()); // read+1 wraps to zero, but no value is published
    ring_hooks::watch_pop=false;
    CHECK(q.try_push(1)); CHECK(q.try_pop()==1); CHECK(!q.try_pop());
}

void rollover_transfer() {
    Queue q(4);
    q.seed_empty(maximum-1);
    for (int i=0;i<100;++i) {
        CHECK(q.try_push(i)); CHECK(q.try_pop()==i);
    }
    CHECK(!q.try_pop());
}
#endif
}

int main(int argc,char** argv) {
    if (argc!=2) return 2;
    std::string_view test=argv[1];
#ifdef LAB05_TEST_MPMC_RING
    if (test=="push_cas_contention") push_cas_contention();
    else if (test=="pop_cas_contention") pop_cas_contention();
    else if (test=="rollover_full") rollover_full();
    else if (test=="rollover_empty") rollover_empty();
    else if (test=="rollover_transfer") rollover_transfer();
    else return 2;
#else
    if (test=="mutex_rollover") rollover<InstrumentedMutexRingQueue>();
    else if (test=="spsc_rollover") rollover<InstrumentedSPSCRingQueue>();
    else if (test=="cached_rollover") rollover<InstrumentedCacheLineUpQueue>();
    else return 2;
#endif
    std::cout << test << " PASS (instrumented)\n";
}
