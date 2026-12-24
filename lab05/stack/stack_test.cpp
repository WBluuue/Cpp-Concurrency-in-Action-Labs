#ifdef LAB05_TEST_RETIRED
#include "retired_treiber_stack.hpp"
#else
#include "mutex_stack.hpp"
#include "treiber_stack.hpp"
#endif

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <latch>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#define CHECK(x) do { if (!(x)) { std::cerr << __FILE__ << ':' << __LINE__ << " CHECK failed: " << #x << '\n'; std::abort(); } } while (false)

struct Tracked {
    inline static std::atomic<int> live{0};
    int value;
    explicit Tracked(int v) : value(v) { ++live; }
    Tracked(const Tracked&) = delete;
    Tracked(Tracked&& other) noexcept : value(other.value) { ++live; }
    ~Tracked() { --live; }
};

template<template<class> class Stack>
void basic() {
    Stack<int> s;
    CHECK(!s.try_pop());
    s.push(7); CHECK(s.try_pop() == 7); CHECK(!s.try_pop());
    for (int i=0;i<100;++i) s.push(i);
    for (int i=99;i>=0;--i) CHECK(s.try_pop() == i);
    CHECK(!s.try_pop());
}

template<template<class> class Stack>
void repeat() {
    Stack<int> s;
    for (std::size_t i=0;i<2000;++i) {
        s.push(static_cast<int>(i)); CHECK(s.try_pop() == static_cast<int>(i));
        CHECK(!s.try_pop());
    }
}

template<template<class> class Stack>
void move_only() {
    Stack<std::unique_ptr<int>> s;
    auto p=std::make_unique<int>(17); auto* address=p.get();
    s.push(std::move(p)); CHECK(!p);
    auto result=s.try_pop(); CHECK(result && result->get()==address && **result==17);
    CHECK(!s.try_pop());
}

template<template<class> class Stack>
void lifetime() {
    CHECK(Tracked::live==0);
    {
        Stack<Tracked> s;
        for (int i=0;i<800;++i) s.push(Tracked(i));
        for (int i=799;i>=600;--i) {
            auto r=s.try_pop(); CHECK(r && r->value==i);
        }
        CHECK(Tracked::live>=600);
    }
    CHECK(Tracked::live==0);
}

void validate_values(const std::vector<std::vector<int>>& data, int total) {
    std::vector<unsigned char> seen(total,0);
    int count=0;
    for (const auto& v:data) for (int x:v) {
        CHECK(x>=0 && x<total); CHECK(seen[x]==0); seen[x]=1; ++count;
    }
    CHECK(count==total);
}

template<template<class> class Stack>
void parallel_push() {
    constexpr int workers=8, count=3000;
    Stack<int> s;
    std::latch go(workers);
    {
        std::vector<std::jthread> threads;
        for (int i=0;i<workers;++i) threads.emplace_back([&,i] {
            go.arrive_and_wait();
            for (int j=0;j<count;++j) s.push(i*count+j);
        });
    }
    // Even the plain TreiberStack has no concurrent pop here.
    std::vector<std::vector<int>> result(1);
    std::array<int,workers> expected; expected.fill(count-1);
    while (auto x=s.try_pop()) {
        CHECK(*x>=0 && *x<workers*count);
        CHECK(*x%count==expected[*x/count]--); // per-producer order in single-consumer drain
        result[0].push_back(*x);
    }
    validate_values(result,workers*count);
}

template<template<class> class Stack>
void parallel_pop() {
    constexpr int workers=8, count=3000;
    Stack<int> s;
    for (int i=0;i<workers*count;++i) s.push(i);
    std::vector<std::vector<int>> results(workers);
    std::latch start(workers);
    {
        std::vector<std::jthread> threads;
        for (int i=0;i<workers;++i) threads.emplace_back([&,i] {
            start.arrive_and_wait();
            for (int j=0;j<count;++j) {
                auto item=s.try_pop(); CHECK(item); results[i].push_back(*item);
            }
        });
    }
    CHECK(!s.try_pop()); validate_values(results,workers*count);
}

template<template<class> class Stack>
void mpmc(int workers=4, int count=4000) {
    CHECK(Tracked::live==0);
    {
        Stack<Tracked> s;
        std::vector<std::vector<int>> results(workers);
        std::latch start(2*workers);
        {
            std::vector<std::jthread> threads;
            for (int i=0;i<workers;++i) threads.emplace_back([&,i] {
                start.arrive_and_wait();
                for (int j=0;j<count;++j) s.push(Tracked(i*count+j));
            });
            for (int i=0;i<workers;++i) threads.emplace_back([&,i] {
                start.arrive_and_wait();
                for (int j=0;j<count;) {
                    if (auto item=s.try_pop()) { results[i].push_back(item->value); ++j; }
                    else std::this_thread::yield();
                }
            });
        }
        CHECK(!s.try_pop()); validate_values(results,workers*count);
        // All returned payloads and temporaries have been destroyed.
#ifdef LAB05_TEST_RETIRED
        // Each remover owns one buffer, so remaining nodes must stay
        // below the threshold per remover.
        CHECK(Tracked::live<=workers*static_cast<int>(reclaim_threshold-1));
        CHECK(Tracked::live<workers*count);
#else
        CHECK(Tracked::live==0);
#endif
    }
    CHECK(Tracked::live==0);
}


#ifdef LAB05_TEST_RETIRED
void retired_exhaustion() {
    RetiredTreiberStack<int> s; s.push(9);
    std::vector<std::unique_ptr<HazardOwner>> owners;
    for (std::size_t i=0;i<max_threads;++i) owners.push_back(std::make_unique<HazardOwner>());
    bool threw=false;
    try { (void)s.try_pop(); } catch (const std::runtime_error&) { threw=true; }
    CHECK(threw); owners.pop_back(); CHECK(s.try_pop()==9); CHECK(!s.try_pop());
}

void retired_isolation() {
    CHECK(Tracked::live==0);
    {
        auto a=std::make_unique<RetiredTreiberStack<Tracked>>();
        RetiredTreiberStack<Tracked> b;
        a->push(Tracked(1)); b.push(Tracked(2));
        { auto item=a->try_pop(); CHECK(item && item->value==1); }
        { auto item=b.try_pop(); CHECK(item && item->value==2); }
        CHECK(Tracked::live==2);
        a.reset(); CHECK(Tracked::live==1);
        b.push(Tracked(3));
        { auto item=b.try_pop(); CHECK(item && item->value==3); }
        CHECK(!b.try_pop());
    }
    CHECK(Tracked::live==0);
}
#endif

template<template<class> class Stack, bool SafePop>
int dispatch(std::string_view test) {
    if(test=="basic") basic<Stack>();
    else if(test=="repeat") repeat<Stack>();
    else if(test=="move_only") move_only<Stack>();
    else if(test=="lifetime") lifetime<Stack>();
    else if(test=="parallel_push") parallel_push<Stack>();
    else if constexpr(SafePop) {
        if(test=="parallel_pop") parallel_pop<Stack>();
        else if(test=="mpmc") mpmc<Stack>();
        else return 2;
    } else return 2;
    return 0;
}

int main(int argc,char** argv) {
    if(argc!=2) return 2;
    std::string_view name=argv[1];
    auto dot=name.find('.');
    auto suite=name.substr(0,dot), test=name.substr(dot+1);
    int result=0;
#ifdef LAB05_TEST_RETIRED
    if(name=="retired.stress") { for(int i=0;i<3;++i) mpmc<RetiredTreiberStack>(8,10000); }
    else if(name=="retired.exhaustion") retired_exhaustion();
    else if(name=="retired.isolation") retired_isolation();
    else if(suite=="retired") result=dispatch<RetiredTreiberStack,true>(test);
    else return 2;
#else
    if(suite=="mutex") result=dispatch<MutexStack,true>(test);
    else if(suite=="treiber") result=dispatch<TreiberStack,false>(test);
    else return 2;
#endif
    if(result==0) std::cout << name << " PASS\n";
    return result;
}
