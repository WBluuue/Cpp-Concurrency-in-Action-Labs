#ifdef LAB05_TEST_MPMC_RING
#include "MPMC_queue.hpp"
#else
#include "mutex_ring_queue.hpp"
#include "lock_free_SPSC_queue.hpp"
#include "cache_lineup_queue.hpp"
#endif

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <latch>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {
void check(bool ok,const char* expression,int line) {
    if (!ok) {
        std::cerr << "CHECK failed at line " << line << ": " << expression << '\n';
        std::abort();
    }
}
#define CHECK(x) check(static_cast<bool>(x),#x,__LINE__)

struct Tracked {
    inline static int live=0,constructed=0,destroyed=0,moves=0;
    int value;
    explicit Tracked(int v) : value(v) { ++live; ++constructed; }
    Tracked(const Tracked&)=delete;
    Tracked(Tracked&& other) noexcept : value(other.value) {
        ++live; ++constructed; ++moves;
        other.value=-1;
    }
    ~Tracked() { --live; ++destroyed; }
};

struct MoveError {};
struct Throwing {
    inline static bool fail_construct=false,fail_move=false;
    inline static int live=0;
    int value;
    explicit Throwing(int v) : value(v) {
        if (fail_construct) throw MoveError{};
        ++live;
    }
    Throwing(const Throwing&)=delete;
    Throwing(Throwing&& other) : value(other.value) {
        if (fail_move) throw MoveError{};
        ++live;
    }
    ~Throwing() { --live; }
};

template<template<class> class Queue>
void invalid_capacity() {
    for (std::size_t capacity:{0u,3u,6u,31u}) {
        bool rejected=false;
        try { Queue<int> q(capacity); }
        catch (const std::runtime_error&) { rejected=true; }
        CHECK(rejected);
    }
}

template<template<class> class Queue,bool CapacityOne>
void capacity_one() {
    if constexpr (CapacityOne) {
        Queue<int> q(1);
        CHECK(!q.try_pop());
        for (int i=0;i<3000;++i) {
            CHECK(q.try_push(i)); CHECK(!q.try_push(-1));
            CHECK(q.try_pop()==i); CHECK(!q.try_pop());
        }
    } else {
        bool rejected=false;
        try { Queue<int> q(1); }
        catch (const std::runtime_error&) { rejected=true; }
        CHECK(rejected);
    }
}

template<template<class> class Queue>
void basic() {
    for (std::size_t capacity:{2u,4u,16u,256u}) {
        Queue<int> q(capacity);
        CHECK(!q.try_pop());
        for (int round=0;round<12;++round) {
            for (std::size_t i=0;i<capacity;++i) CHECK(q.try_push(round*1000+static_cast<int>(i)));
            CHECK(!q.try_push(-1));
            for (std::size_t i=0;i<capacity;++i) CHECK(q.try_pop()==round*1000+static_cast<int>(i));
            CHECK(!q.try_pop());
        }
    }
}

template<template<class> class Queue,bool CapacityOne>
void model_reuse() {
    for (std::size_t capacity:{1u,2u,4u,16u,256u}) {
        if (!CapacityOne && capacity==1) continue;
        Queue<int> q(capacity);
        std::deque<int> expected;
        std::uint32_t rng=20261224;
        // Quiescent operations can be checked against ordinary bounded FIFO
        // semantics, including for a sequence-based MPMC queue.
        for (int i=0;i<30000;++i) {
            rng=rng*1664525u+1013904223u;
            if ((rng>>30)<2) {
                bool result=q.try_push(i);
                CHECK(result==(expected.size()<capacity));
                if (result) expected.push_back(i);
            } else {
                auto result=q.try_pop();
                CHECK(static_cast<bool>(result)==!expected.empty());
                if (result) { CHECK(*result==expected.front()); expected.pop_front(); }
            }
        }
        for (auto value:expected) CHECK(q.try_pop()==value);
        CHECK(!q.try_pop());
    }
}

template<template<class> class Queue>
void move_only() {
    Queue<std::unique_ptr<int>> q(2);
    auto a=std::make_unique<int>(17),b=std::make_unique<int>(18),c=std::make_unique<int>(19);
    auto* address=c.get();
    CHECK(q.try_push(std::move(a)) && !a);
    CHECK(q.try_push(std::move(b)) && !b);
    CHECK(!q.try_push(std::move(c)) && c.get()==address);
    auto first=q.try_pop(); CHECK(first && **first==17);
    CHECK(q.try_push(std::move(c)) && !c);
    auto second=q.try_pop(); CHECK(second && **second==18);
    auto third=q.try_pop(); CHECK(third && third->get()==address && **third==19);
    CHECK(!q.try_pop());
}

template<template<class> class Queue>
void lifetime() {
    CHECK(Tracked::live==0);
    {
        Queue<Tracked> q(4);
        CHECK(Tracked::live==0);
        for (int i=0;i<4;++i) CHECK(q.try_push(i)); // constructs directly in optional
        CHECK(Tracked::live==4);
        Tracked item(99);
        const int moves=Tracked::moves, constructed=Tracked::constructed;
        CHECK(!q.try_push(std::move(item)));
        CHECK(item.value==99 && Tracked::moves==moves && Tracked::constructed==constructed);
        { auto result=q.try_pop(); CHECK(result && result->value==0); }
        CHECK(Tracked::live==4);
        CHECK(q.try_push(std::move(item)) && item.value==-1);
        CHECK(Tracked::live==5);
        for (int i=1;i<4;++i) {
            auto result=q.try_pop(); CHECK(result && result->value==i);
        }
        CHECK(Tracked::live==2); // item and one queued object
        // Nonempty destruction and move-only, non-default-constructible payload.
    }
    CHECK(Tracked::live==0 && Tracked::constructed==Tracked::destroyed);
}

template<template<class> class Queue>
void exception_paths() {
    CHECK(Throwing::live==0);
    {
        Queue<Throwing> q(2);
        CHECK(q.try_push(1));
        bool threw=false;
        Throwing::fail_construct=true;
        try { (void)q.try_push(2); } catch (const MoveError&) { threw=true; }
        Throwing::fail_construct=false;
        CHECK(threw && Throwing::live==1);
        CHECK(q.try_push(2));
        threw=false;
        Throwing::fail_move=true;
        try { (void)q.try_pop(); } catch (const MoveError&) { threw=true; }
        Throwing::fail_move=false;
        CHECK(threw && Throwing::live==2);
        { auto item=q.try_pop(); CHECK(item && item->value==1); }
        { auto item=q.try_pop(); CHECK(item && item->value==2); }
        CHECK(!q.try_pop());
        CHECK(q.try_push(3));
    }
    CHECK(Throwing::live==0);
}

void verify(const std::vector<std::vector<int>>& results,int producers,int per_producer) {
    std::vector<unsigned char> seen(producers*per_producer,0);
    int consumed=0;
    for (const auto& local:results) {
        std::vector<int> last(producers,-1);
        for (auto value:local) {
            CHECK(value>=0 && value<producers*per_producer);
            CHECK(!seen[value]);
            seen[value]=1;
            ++consumed;
            const int producer=value/per_producer,sequence=value%per_producer;
            // Consecutive operations of one consumer preserve producer order.
            // Only a single consumer must observe every element in sequence.
            CHECK(sequence>last[producer]);
            if (results.size()==1) CHECK(sequence==last[producer]+1);
            last[producer]=sequence;
        }
    }
    CHECK(consumed==producers*per_producer);
}

template<template<class> class Queue>
void transfer(std::size_t capacity,int producers,int consumers,int per_producer) {
    CHECK(producers*per_producer%consumers==0);
    std::cout << "capacity=" << capacity << " " << producers << "P" << consumers
              << "C items=" << producers*per_producer << std::endl;
    Queue<int> q(capacity);
    const int quota=producers*per_producer/consumers;
    std::latch start(producers+consumers),producers_done(producers);
    std::vector<std::vector<int>> results(consumers);
    {
        std::vector<std::jthread> threads;
        for (int p=0;p<producers;++p) threads.emplace_back([&,p] {
            start.arrive_and_wait();
            for (int i=0;i<per_producer;++i) {
                while (!q.try_push(p*per_producer+i)) std::this_thread::yield();
            }
            producers_done.count_down();
        });
        for (int c=0;c<consumers;++c) threads.emplace_back([&,c] {
            auto& local=results[c]; local.reserve(quota);
            start.arrive_and_wait();
            // A failed pop can mean the next ticket is unpublished. Consumers
            // finish by exact quotas, never by observing one failed pop.
            while (static_cast<int>(local.size())<quota) {
                if (auto item=q.try_pop()) local.push_back(*item);
                else std::this_thread::yield();
            }
        });
    }
    CHECK(producers_done.try_wait());
    CHECK(!q.try_pop());
    verify(results,producers,per_producer);
}

#ifdef LAB05_TEST_MPMC_RING
struct Gate {
    std::latch entered{1},resume{1};
    void pause() noexcept { entered.count_down(); resume.wait(); }
};
struct Input {
    int value;
    Gate* construct_gate=nullptr;
    Gate* move_gate=nullptr;
};
struct PausedValue {
    int value;
    Gate* move_gate;
    explicit PausedValue(Input input) noexcept : value(input.value),move_gate(input.move_gate) {
        if (input.construct_gate) input.construct_gate->pause();
    }
    PausedValue(const PausedValue&)=delete;
    PausedValue(PausedValue&& other) noexcept : value(other.value),move_gate(nullptr) {
        if (other.move_gate) other.move_gate->pause();
        other.move_gate=nullptr;
    }
};

void producer_gap() {
    MPMCQueue<PausedValue> q(2);
    Gate g;
    std::jthread first([&] { CHECK(q.try_push(Input{1,&g})); });
    g.entered.wait(); // first ticket reserved, its value not yet published
    CHECK(q.try_push(Input{2}));
    CHECK(!q.try_pop()); // second ticket's value cannot overtake the first
    CHECK(!q.try_push(Input{3}));
    g.resume.count_down(); first.join();
    auto a=q.try_pop(),b=q.try_pop();
    CHECK(a && a->value==1 && b && b->value==2);
    CHECK(!q.try_pop()); CHECK(q.try_push(Input{3}));
    auto c=q.try_pop(); CHECK(c && c->value==3);
}

void consumer_gap() {
    MPMCQueue<PausedValue> q(2);
    Gate g;
    CHECK(q.try_push(Input{1,nullptr,&g})); CHECK(q.try_push(Input{2}));
    std::jthread first([&] {
        auto a=q.try_pop(); CHECK(a && a->value==1);
    });
    g.entered.wait(); // first consumer reserved the slot but has not released it
    auto b=q.try_pop(); CHECK(b && b->value==2);
    CHECK(!q.try_push(Input{3})); // next write cannot overtake an unreleased slot
    CHECK(!q.try_pop());
    g.resume.count_down(); first.join();
    CHECK(q.try_push(Input{3})); CHECK(q.try_push(Input{4}));
    auto c=q.try_pop(),d=q.try_pop();
    CHECK(c && c->value==3 && d && d->value==4); CHECK(!q.try_pop());
}
#endif

template<template<class> class Queue,bool CapacityOne,bool Multi>
int dispatch(std::string_view test) {
    constexpr std::size_t small=CapacityOne?1:2;
    if (test=="invalid_capacity") invalid_capacity<Queue>();
    else if (test=="capacity_one") capacity_one<Queue,CapacityOne>();
    else if (test=="basic") basic<Queue>();
    else if (test=="model_reuse") model_reuse<Queue,CapacityOne>();
    else if (test=="move_only") move_only<Queue>();
    else if (test=="lifetime") lifetime<Queue>();
    else if (test=="spsc") {
        for (std::size_t capacity:{1u,2u,16u,256u}) {
            if (capacity<small) continue;
            transfer<Queue>(capacity,1,1,16000);
        }
    } else if (test=="stress") {
        if constexpr (Multi) {
            for (int round=0;round<3;++round) transfer<Queue>(small,4,4,20000);
            transfer<Queue>(4,8,8,10000);
        } else {
            transfer<Queue>(small,1,1,200000);
            transfer<Queue>(16,1,1,200000);
        }
    } else if constexpr (Multi) {
        if (test=="mpsc") transfer<Queue>(small,4,1,8000);
        else if (test=="spmc") transfer<Queue>(small,1,4,32000);
        else if (test=="mpmc") {
            transfer<Queue>(small,4,4,8000);
            transfer<Queue>(256,4,4,8000);
        } else if constexpr (CapacityOne) {
            if (test=="exception") exception_paths<Queue>();
            else return 2;
        } else return 2;
    } else if (test=="exception") exception_paths<Queue>();
    else return 2;
    return 0;
}
}

int main(int argc,char** argv) {
    if (argc!=2) return 2;
    std::string_view name=argv[1];
    const auto dot=name.find('.');
    const auto suite=name.substr(0,dot),test=name.substr(dot+1);
    int result=0;
#ifdef LAB05_TEST_MPMC_RING
    if (name=="mpmc_ring.producer_gap") producer_gap();
    else if (name=="mpmc_ring.consumer_gap") consumer_gap();
    else if (suite=="mpmc_ring") result=dispatch<MPMCQueue,false,true>(test);
    else return 2;
#else
    if (suite=="mutex_ring") result=dispatch<MutexRingQueue,true,true>(test);
    else if (suite=="spsc_ring") result=dispatch<SPSCRingQueue,true,false>(test);
    else if (suite=="cached_ring") result=dispatch<CacheLineUpQueue,true,false>(test);
    else return 2;
#endif
    if (result==0) std::cout << name << " PASS\n";
    return result;
}
