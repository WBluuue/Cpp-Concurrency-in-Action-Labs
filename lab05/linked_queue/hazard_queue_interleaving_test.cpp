#include <atomic>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <latch>
#include <memory>
#include <string_view>
#include <thread>

// These callbacks exist solely in the generated test copy. Per-thread hooks
// pause individual operations without adding a lock to the queue itself.
namespace queue_hooks {
using Hook=std::function<void(void*,void*)>;
thread_local Hook pre_link,post_link,pre_publish,post_head;
thread_local unsigned link_failures=0,head_retries=0;
std::atomic<void*> watched{nullptr},watched_old{nullptr};
std::atomic<int> destroyed_watched{0},destroyed_old{0},destroyed_total{0};

void before_link(void* a,void* b) { if (pre_link) pre_link(a,b); }
void after_link(void* a,void* b) { if (post_link) post_link(a,b); }
void before_next_publish(void* a,void* b) { if (pre_publish) pre_publish(a,b); }
void after_head(void* a,void* b) { if (post_head) post_head(a,b); }
void link_failed() { ++link_failures; }
void head_retry() { ++head_retries; }
void destroyed(void* p) {
    ++destroyed_total;
    if (p==watched.load()) ++destroyed_watched;
    if (p==watched_old.load()) ++destroyed_old;
}
}

#include "instrumented_hazard_queue.hpp"

namespace {
using Queue=InstrumentedHazardQueue<int>;
void check(bool ok,const char* expr,int line) {
    if (!ok) {
        std::cerr << "CHECK failed at line " << line << ": " << expr << '\n';
        std::abort();
    }
}
#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)

void cycle(Queue& q,std::size_t count) {
    for (std::size_t i=0;i<count;++i) {
        q.push(100);
        CHECK(q.try_pop()==100);
    }
}

void tail_cas_contention() {
    auto q=std::make_unique<Queue>();
    std::latch observed(2), first_go(1), second_go(1), linked(1), finish(1);
    std::atomic<unsigned> failures{0};
    void* first_tail=nullptr;
    void* second_tail=nullptr;
    std::jthread first([&] {
        queue_hooks::pre_link=[&](void* tail,void*) {
            first_tail=tail; observed.count_down(); first_go.wait();
        };
        queue_hooks::post_link=[&](void* old,void* node) {
            CHECK(is_hazard(old) && is_hazard(node));
            linked.count_down(); finish.wait();
        };
        q->push(1);
    });
    std::jthread second([&] {
        bool once=false;
        queue_hooks::pre_link=[&](void* tail,void*) {
            if (!once) {
                once=true; second_tail=tail; observed.count_down(); second_go.wait();
            }
        };
        queue_hooks::post_link=[](void* old,void* node) {
            CHECK(is_hazard(old) && is_hazard(node));
        };
        q->push(2);
        failures=queue_hooks::link_failures;
    });
    observed.wait();
    CHECK(first_tail==second_tail);
    first_go.count_down(); linked.wait();
    // First has linked its node, but tail still points to the original dummy.
    second_go.count_down(); second.join();
    CHECK(failures>=1);
    finish.count_down(); first.join();
    // Both pushes must have completed and linked a node while the first
    // producer was paused. Explicitly destroy the producer-only chain.
    q.reset();
    CHECK(queue_hooks::destroyed_total==3);
}

void consumer_tail_help() {
    Queue q;
    std::latch linked(1),resume(1);
    std::jthread writer([&] {
        queue_hooks::post_link=[&](void* old,void* node) {
            queue_hooks::watched_old=old;
            queue_hooks::watched=node;
            linked.count_down(); resume.wait();
        };
        q.push(1);
    });
    linked.wait();
    CHECK(is_hazard(queue_hooks::watched.load()));
    CHECK(q.try_pop()==1); // consumer must help advance the lagging tail
    cycle(q,3*reclaim_threshold);
    CHECK(queue_hooks::destroyed_watched==0);
    CHECK(queue_hooks::destroyed_old==0);
    resume.count_down(); writer.join();
    cycle(q,reclaim_threshold);
    CHECK(queue_hooks::destroyed_watched>=1);
    CHECK(queue_hooks::destroyed_old>=1);
    CHECK(!q.try_pop());
}

void pause_after_head() {
    Queue q;
    q.push(1); q.push(2);
    std::latch advanced(1),resume(1);
    std::jthread first([&] {
        queue_hooks::post_head=[&](void*,void* node) {
            queue_hooks::watched=node;
            advanced.count_down(); resume.wait();
        };
        CHECK(q.try_pop()==1);
    });
    advanced.wait();
    CHECK(is_hazard(queue_hooks::watched.load()));
    CHECK(q.try_pop()==2); // second consumer passes the paused first consumer
    cycle(q,3*reclaim_threshold);
    CHECK(queue_hooks::destroyed_watched==0);
    resume.count_down(); first.join();
    cycle(q,reclaim_threshold);
    CHECK(queue_hooks::destroyed_watched>=1);
    CHECK(!q.try_pop());
}

void pause_before_next_publish() {
    Queue q;
    q.push(1); q.push(2);
    std::latch observed(1),resume(1);
    std::atomic<unsigned> retries{0};
    std::jthread first([&] {
        bool once=false;
        queue_hooks::pre_publish=[&](void* old,void* next) {
            if (!once) {
                once=true;
                queue_hooks::watched_old=old;
                queue_hooks::watched=next;
                observed.count_down(); resume.wait();
            }
        };
        CHECK(q.try_pop()==3);
        retries=queue_hooks::head_retries;
    });
    observed.wait();
    CHECK(is_hazard(queue_hooks::watched_old.load()));
    CHECK(!is_hazard(queue_hooks::watched.load()));
    CHECK(q.try_pop()==1); CHECK(q.try_pop()==2);
    cycle(q,3*reclaim_threshold);
    // The old head is protected, while the as-yet-unpublished successor
    // has already been removed and reclaimed by the other consumer.
    CHECK(queue_hooks::destroyed_old==0);
    CHECK(queue_hooks::destroyed_watched>=1);
    q.push(3);
    resume.count_down(); first.join();
    CHECK(retries>=1);
    CHECK(!q.try_pop());
}

void reclamation_rounds() {
    const auto count=3*reclaim_threshold+17;
    {
        Queue q;
        cycle(q,count);
        CHECK(queue_hooks::destroyed_total==static_cast<int>(3*reclaim_threshold));
        CHECK(!q.try_pop());
    }
    CHECK(queue_hooks::destroyed_total==static_cast<int>(count+1));
}

void buffer_handoff() {
    {
        Queue a,b;
        for (std::size_t i=0;i<reclaim_threshold;++i) {
            a.push(static_cast<int>(i)); b.push(static_cast<int>(i+10000));
        }
        std::size_t id=max_threads;
        std::latch acquired(1);
        std::jthread first([&] {
            id=get_hazard_owner().get_index(); acquired.count_down();
            for (int i=0;i<17;++i) {
                CHECK(a.try_pop()==i); CHECK(b.try_pop()==i+10000);
            }
        });
        acquired.wait();
        std::jthread second([&] {
            // The acquire in HazardOwner's CAS orders access to the saved
            // buffers. The relaxed polling itself cannot provide that HB.
            while (hazard_records[id].used_.load(std::memory_order_relaxed))
                std::this_thread::yield();
            CHECK(get_hazard_owner().get_index()==id);
            CHECK(queue_hooks::destroyed_total==0);
            for (std::size_t i=17;i<reclaim_threshold;++i) CHECK(a.try_pop()==static_cast<int>(i));
            CHECK(queue_hooks::destroyed_total==static_cast<int>(reclaim_threshold));
            for (std::size_t i=17;i<reclaim_threshold;++i) CHECK(b.try_pop()==static_cast<int>(i+10000));
            CHECK(queue_hooks::destroyed_total==static_cast<int>(2*reclaim_threshold));
        });
        second.join(); first.join();
        CHECK(!a.try_pop() && !b.try_pop());
    }
    CHECK(queue_hooks::destroyed_total==static_cast<int>(2*reclaim_threshold+2));
}
}

int main(int argc,char** argv) {
    if (argc!=2) return 2;
    std::string_view test=argv[1];
    if (test=="tail_cas_contention") tail_cas_contention();
    else if (test=="consumer_tail_help") consumer_tail_help();
    else if (test=="pause_after_head") pause_after_head();
    else if (test=="pause_before_next_publish") pause_before_next_publish();
    else if (test=="reclamation_rounds") reclamation_rounds();
    else if (test=="buffer_handoff") buffer_handoff();
    else return 2;
    std::cout << test << " PASS (instrumented)\n";
}
