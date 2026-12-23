#include "single_lock_queue.hpp"
#include "two_lock_queue.hpp"
#include "michael_scott_queue.hpp"
#include "hazard_queue.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <latch>
#include <memory>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {
void check(bool ok, const char* expr, int line) {
    if (!ok) {
        std::cerr << "CHECK failed at line " << line << ": " << expr << '\n';
        std::abort();
    }
}
#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)

struct Tracked {
    inline static std::atomic<int> live{0};
    int value;
    explicit Tracked(int v) : value(v) { ++live; }
    Tracked(const Tracked&) = delete;
    Tracked(Tracked&& other) noexcept : value(other.value) { ++live; }
    ~Tracked() { --live; }
};

struct MoveError {};
struct Throwing {
    inline static int live=0;
    inline static bool fail=false;
    int value;
    explicit Throwing(int v) : value(v) { ++live; }
    Throwing(const Throwing&) = delete;
    Throwing(Throwing&& other) : value(other.value) {
        if (fail) throw MoveError{};
        ++live;
    }
    ~Throwing() { --live; }
};

template<template<class> class Queue>
void basic() {
    Queue<int> q;
    CHECK(!q.try_pop());
    q.push(7);
    CHECK(q.try_pop()==7);
    CHECK(!q.try_pop());
    for (int i=0;i<100;++i) q.push(i);
    for (int i=0;i<100;++i) CHECK(q.try_pop()==i);
    CHECK(!q.try_pop());
}

template<template<class> class Queue>
void refill() {
    Queue<int> q;
    for (int r=0;r<100;++r) {
        CHECK(!q.try_pop());
        for (int i=0;i<31;++i) q.push(r*31+i);
        for (int i=0;i<31;++i) CHECK(q.try_pop()==r*31+i);
        q.push(r);
        CHECK(q.try_pop()==r);
    }
    CHECK(!q.try_pop());
}

template<template<class> class Queue>
void move_only() {
    Queue<std::unique_ptr<int>> q;
    auto item=std::make_unique<int>(17);
    auto* addr=item.get();
    q.push(std::move(item));
    CHECK(!item);
    auto result=q.try_pop();
    CHECK(result && result->get()==addr && **result==17);
    CHECK(!q.try_pop());
}

template<template<class> class Queue>
void lifetime() {
    CHECK(Tracked::live==0);
    {
        // Tracked has no default constructor. The dummy must not construct it.
        Queue<Tracked> q;
        CHECK(Tracked::live==0);
        for (int i=0;i<800;++i) q.push(Tracked(i));
        CHECK(Tracked::live==800);
        for (int i=0;i<200;++i) {
            auto result=q.try_pop();
            CHECK(result && result->value==i);
        }
        // Retired dummy nodes must no longer own payloads.
        CHECK(Tracked::live==600);
    }
    CHECK(Tracked::live==0);
}

template<template<class> class Queue>
void push_exception() {
    CHECK(Throwing::live==0);
    {
        Queue<Throwing> q;
        q.push(Throwing(1));
        bool threw=false;
        Throwing::fail=true;
        try { q.push(Throwing(2)); } catch (const MoveError&) { threw=true; }
        Throwing::fail=false;
        CHECK(threw && Throwing::live==1);
        auto item=q.try_pop();
        CHECK(item && item->value==1);
        CHECK(!q.try_pop());
    }
    CHECK(Throwing::live==0);
}

template<template<class> class Queue>
int pop_exception() {
    CHECK(Throwing::live==0);
    {
        Queue<Throwing> q;
        q.push(Throwing(1));
        q.push(Throwing(2));
        bool threw=false;
        Throwing::fail=true;
        try { (void)q.try_pop(); } catch (const MoveError&) { threw=true; }
        Throwing::fail=false;
        CHECK(threw);
        // Implementations may remove the element before throwing. The rest
        // of the FIFO must remain usable; the failed move in this type leaves
        // the source unchanged if it remains in the queue.
        auto result=q.try_pop();
        CHECK(result);
        if (result->value==1) {
            auto second=q.try_pop();
            CHECK(second && second->value==2);
        } else {
            CHECK(result->value==2);
        }
        CHECK(!q.try_pop());
    }
    if (Throwing::live!=0) {
        std::cerr << "Payloads still alive after destruction: " << Throwing::live << '\n';
        return 1;
    }
    return 0; // process exits normally, including when a dummy node leaks
}

void verify_values(const std::vector<std::vector<int>>& results, int producers, int count) {
    std::vector<unsigned char> seen(producers*count,0);
    std::vector<int> expected(producers,0);
    int consumed=0;
    for (const auto& local:results) {
        for (int item:local) {
            CHECK(item>=0 && item<producers*count);
            CHECK(seen[item]==0);
            seen[item]=1;
            ++consumed;
            // Only a single consumer observes the complete dequeue order.
            if (results.size()==1) CHECK(item%count==expected[item/count]++);
        }
    }
    CHECK(consumed==producers*count);
}

template<template<class> class Queue>
void parallel_push() {
    constexpr int producers=8, count=3000;
    Queue<int> q;
    std::latch start(producers);
    {
        std::vector<std::jthread> threads;
        for (int p=0;p<producers;++p) threads.emplace_back([&,p] {
            start.arrive_and_wait();
            for (int i=0;i<count;++i) q.push(p*count+i);
        });
    }
    // MichaelScottQueue also uses this path: no pop runs until all pushers join.
    std::vector<std::vector<int>> results(1);
    for (int i=0;i<producers*count;++i) {
        auto item=q.try_pop();
        CHECK(item);
        results[0].push_back(*item);
    }
    CHECK(!q.try_pop());
    verify_values(results,producers,count);
}

template<template<class> class Queue>
void concurrent_transfer(int producers, int consumers, int count) {
    CHECK(producers*count%consumers==0);
    Queue<int> q;
    const int quota=producers*count/consumers;
    std::latch start(producers+consumers);
    std::vector<std::vector<int>> results(consumers);
    {
        std::vector<std::jthread> threads;
        for (int p=0;p<producers;++p) threads.emplace_back([&,p] {
            start.arrive_and_wait();
            for (int i=0;i<count;++i) q.push(p*count+i);
        });
        for (int c=0;c<consumers;++c) threads.emplace_back([&,c] {
            auto& local=results[c];
            local.reserve(quota);
            start.arrive_and_wait();
            while (static_cast<int>(local.size())<quota) {
                if (auto item=q.try_pop()) local.push_back(*item);
                else std::this_thread::yield();
            }
        });
    }
    CHECK(!q.try_pop());
    verify_values(results,producers,count);
}

struct Operation {
    bool push=false;
    int value=0;
    std::optional<int> result;
    unsigned begin=0,end=0;
};

bool legal_history(const std::vector<Operation>& history,
                   const std::vector<std::uint32_t>& predecessors,
                   std::uint32_t placed, std::deque<int> model) {
    if (placed==(std::uint32_t{1}<<history.size())-1) return model.empty();
    for (std::size_t i=0;i<history.size();++i) {
        const auto bit=std::uint32_t{1}<<i;
        if ((placed&bit) || (predecessors[i]&~placed)) continue;
        const auto& op=history[i];
        auto next=model;
        if (op.push) next.push_back(op.value);
        else if (op.result) {
            if (next.empty() || next.front()!=*op.result) continue;
            next.pop_front();
        } else if (!next.empty()) continue;
        if (legal_history(history,predecessors,placed|bit,std::move(next))) return true;
    }
    return false;
}

template<template<class> class Queue>
void linearization() {
    // Explore every sequential FIFO ordering consistent with real-time intervals.
    // A pop's return timestamp does not determine its linearization point.
    for (int trial=0;trial<64;++trial) {
        Queue<int> q;
        std::atomic<unsigned> clock{0};
        std::latch start(3);
        std::vector<Operation> history(9);
        auto run=[&](Operation& op, bool push, int value) {
            op.push=push;
            op.value=value;
            op.begin=clock.fetch_add(1);
            if (push) q.push(value);
            else op.result=q.try_pop();
            op.end=clock.fetch_add(1);
        };
        {
            std::vector<std::jthread> threads;
            for (int t=0;t<3;++t) threads.emplace_back([&,t] {
                start.arrive_and_wait();
                for (int j=0;j<3;++j) {
                    const bool push=(t+j+trial)%2==0;
                    run(history[t*3+j],push,t*3+j);
                }
            });
        }
        // Record the final drain (including an empty pop) in the same history.
        for (int i=0;i<6;++i) {
            Operation op;
            run(op,false,0);
            history.push_back(op);
            if (!op.result) break;
        }
        CHECK(!history.back().result && history.size()<32);
        std::vector<std::uint32_t> predecessors(history.size(),0);
        for (std::size_t i=0;i<history.size();++i)
            for (std::size_t j=0;j<history.size();++j)
                if (history[j].end<history[i].begin) predecessors[i]|=std::uint32_t{1}<<j;
        if (!legal_history(history,predecessors,0,{})) {
            for (const auto& op:history) {
                std::cerr << '[' << op.begin << ',' << op.end << "] "
                          << (op.push?"push ":"pop ");
                if (op.push) std::cerr << op.value;
                else if (op.result) std::cerr << *op.result;
                else std::cerr << "empty";
                std::cerr << '\n';
            }
            CHECK(false);
        }
    }
}

void hazard_instance_reuse() {
    // Deliberately leave a partially filled retirement buffer on thread exit.
    const int count=static_cast<int>(reclaim_threshold)+17;
    HazardQueue<Tracked> a,b;
    for (int i=0;i<count;++i) {
        a.push(Tracked(i));
        b.push(Tracked(10000+i));
    }
    std::size_t record=max_threads;
    std::jthread first([&] {
        record=get_hazard_owner().get_index();
        for (int i=0;i<17;++i) {
            auto item=a.try_pop(); CHECK(item && item->value==i);
            auto other=b.try_pop(); CHECK(other && other->value==10000+i);
        }
    });
    first.join();
    CHECK(!hazard_records[record].used_.load());
    std::jthread second([&] {
        CHECK(get_hazard_owner().get_index()==record);
        for (int i=17;i<count;++i) {
            auto item=a.try_pop(); CHECK(item && item->value==i);
            auto other=b.try_pop(); CHECK(other && other->value==10000+i);
        }
    });
    second.join();
    CHECK(!a.try_pop() && !b.try_pop());
    CHECK(Tracked::live==0);
}

void hazard_push_only() {
    constexpr int workers=8,count=3000;
    CHECK(Tracked::live==0);
    {
        HazardQueue<Tracked> q;
        std::latch start(workers);
        {
            std::vector<std::jthread> threads;
            for (int p=0;p<workers;++p) threads.emplace_back([&,p] {
                start.arrive_and_wait();
                for (int i=0;i<count;++i) q.push(Tracked(p*count+i));
            });
        }
        CHECK(Tracked::live==workers*count);
    }
    CHECK(Tracked::live==0);
}

template<template<class> class Queue, bool ConcurrentPop>
int dispatch(std::string_view test) {
    if (test=="basic") basic<Queue>();
    else if (test=="refill") refill<Queue>();
    else if (test=="move_only") move_only<Queue>();
    else if (test=="lifetime") lifetime<Queue>();
    else if (test=="parallel_push") parallel_push<Queue>();
    else if (test=="push_exception") push_exception<Queue>();
    else if (test=="pop_exception") {
        // Let the worker exit before LeakSanitizer scans for roots. A stale
        // pointer left in a live stack frame could otherwise mask a leak.
        int result=0;
        std::jthread worker([&] { result=pop_exception<Queue>(); });
        worker.join();
        return result;
    }
    else if constexpr (ConcurrentPop) {
        if (test=="spsc") concurrent_transfer<Queue>(1,1,12000);
        else if (test=="mpsc") concurrent_transfer<Queue>(4,1,4000);
        else if (test=="spmc") concurrent_transfer<Queue>(1,4,16000);
        else if (test=="mpmc") concurrent_transfer<Queue>(4,4,4000);
        else if (test=="linearization") linearization<Queue>();
        else if (test=="stress") {
            for (int i=0;i<3;++i) concurrent_transfer<Queue>(8,8,10000);
        } else return 2;
    } else return 2;
    return 0;
}
}

int main(int argc,char** argv) {
    if (argc!=2) return 2;
    std::string_view name=argv[1];
    auto dot=name.find('.');
    auto suite=name.substr(0,dot),test=name.substr(dot+1);
    int result=0;
    if (suite=="single_queue") result=dispatch<SingleLockQueue,true>(test);
    else if (suite=="two_queue") result=dispatch<TwoLockQueue,true>(test);
    else if (suite=="ms_queue") result=dispatch<MichaelScottQueue,false>(test);
    else if (name=="hazard_queue.instance_reuse") hazard_instance_reuse();
    else if (name=="hazard_queue.push_only") hazard_push_only();
    else if (suite=="hazard_queue") result=dispatch<HazardQueue,true>(test);
    else return 2;
    if (result==0) std::cout << name << " PASS\n";
    return result;
}
