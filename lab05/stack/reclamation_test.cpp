#include "hazard_pointer.hpp"
#include "retired_list.hpp"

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
#include <vector>

#define CHECK(x) do { if (!(x)) { std::cerr << __FILE__ << ':' << __LINE__ << " CHECK failed: " << #x << '\n'; std::abort(); } } while (false)

struct Node {
    std::atomic<int>& destroyed;
    int value;
    explicit Node(std::atomic<int>& d, int v = 42) : destroyed(d), value(v) {}
    ~Node() { ++destroyed; }
};

using List = RetiredList<Node>;

void overflow_owner_pool() {
    bool threw = false;
    try { HazardOwner owner; } catch (const std::runtime_error&) { threw = true; }
    CHECK(threw);
}

void hp_exclusive() {
    std::array<std::size_t,max_threads> ids{};
    std::latch ready(max_threads), release(1);
    {
        std::vector<std::jthread> threads;
        for (std::size_t i=0;i<max_threads;++i) threads.emplace_back([&,i] {
            HazardOwner owner;
            ids[i]=owner.get_index(); ready.count_down(); release.wait();
        });
        ready.wait();
        std::array<bool,max_threads> seen{};
        for (auto id:ids) { CHECK(id<max_threads && !seen[id]); seen[id]=true; }
        overflow_owner_pool(); release.count_down();
    }
    for (const auto& r:hazard_records) CHECK(!r.used_.load());
}

void hp_slots() {
    int a=1,b=2,c=3;
    std::atomic<int*> x(&a),y(&b),z(&c);
    {
        HazardGuard g0(0),g1(1),g2(2);
        CHECK(g0.protect(x)==&a); CHECK(g1.protect(y)==&b); CHECK(g2.protect(z)==&c);
        CHECK(is_hazard(&a) && is_hazard(&b) && is_hazard(&c));
        g1.reset(); CHECK(!is_hazard(&b)); CHECK(is_hazard(&a) && is_hazard(&c));
        y.store(nullptr); CHECK(g1.protect(y)==nullptr); CHECK(!is_hazard(&b));
        x.store(&b); CHECK(g0.protect(x)==&b); CHECK(!is_hazard(&a) && is_hazard(&b));
    }
    CHECK(!is_hazard(&a) && !is_hazard(&b) && !is_hazard(&c));
}

void hp_owner_reuse() {
    int value=1; std::size_t first=max_threads;
    std::jthread a([&] {
        HazardOwner owner; first=owner.get_index();
        for (std::size_t i=0;i<slots_per_thread;++i) owner.get_pointer(i).store(&value);
    }); a.join();
    CHECK(!is_hazard(&value) && !hazard_records[first].used_.load());
    std::jthread b([&] {
        HazardOwner owner; CHECK(owner.get_index()==first);
        for (std::size_t i=0;i<slots_per_thread;++i) CHECK(owner.get_pointer(i).load()==nullptr);
    }); b.join();
}

void hp_exhaustion() {
    std::vector<std::unique_ptr<HazardOwner>> owners;
    for (std::size_t i=0;i<max_threads;++i) owners.push_back(std::make_unique<HazardOwner>());
    overflow_owner_pool();
    auto id=owners[17]->get_index(); owners[17].reset();
    HazardOwner owner; CHECK(owner.get_index()==id);
}

void list_unprotected() {
    std::atomic<int> d{0}; List l;
    l.retire(new Node(d)); CHECK(d==0); l.scan(); CHECK(d==1); l.scan(); CHECK(d==1);
}

void list_protected() {
    std::atomic<int> d{0}; List l;
    std::atomic<Node*> source(new Node(d)); HazardGuard g;
    auto* p=g.protect(source); source.store(nullptr); l.retire(p); l.scan();
    CHECK(d==0 && p->value==42); g.reset(); l.scan(); CHECK(d==1);
}

void list_threshold() {
    std::atomic<int> d{0}; List l;
    for (std::size_t i=0;i<reclaim_threshold-1;++i) l.retire(new Node(d));
    CHECK(d==0); l.retire(new Node(d)); CHECK(d==static_cast<int>(reclaim_threshold));
    for (std::size_t i=0;i<reclaim_threshold;++i) l.retire(new Node(d));
    CHECK(d==static_cast<int>(2*reclaim_threshold));
}

void list_compact() {
    std::atomic<int> kept{0}, freed{0}; List l;
    std::array<std::atomic<Node*>,slots_per_thread> sources{};
    HazardGuard g0(0),g1(1),g2(2);
    std::array<HazardGuard*,slots_per_thread> guards{&g0,&g1,&g2};
    for (std::size_t i=0;i<slots_per_thread;++i) {
        l.retire(new Node(freed));
        sources[i].store(new Node(kept,static_cast<int>(i)));
        auto* p=guards[i]->protect(sources[i]); sources[i].store(nullptr); l.retire(p);
    }
    for (std::size_t i=2*slots_per_thread;i<reclaim_threshold;++i) l.retire(new Node(freed));
    CHECK(kept==0 && freed==static_cast<int>(reclaim_threshold-slots_per_thread));
    g1.reset(); l.scan(); CHECK(kept==1);
    for (std::size_t i=0;i<reclaim_threshold-2;++i) l.retire(new Node(freed));
    CHECK(kept==1 && freed==static_cast<int>(2*reclaim_threshold-slots_per_thread-2));
    g0.reset(); g2.reset(); l.scan(); CHECK(kept==3);
}

void list_shared_protection() {
    std::atomic<int> d{0}; List l;
    std::atomic<Node*> source(new Node(d)); HazardGuard g0(0),g1(1);
    auto* p=g0.protect(source); CHECK(g1.protect(source)==p); source.store(nullptr); l.retire(p);
    g0.reset(); l.scan(); CHECK(d==0); g1.reset(); l.scan(); CHECK(d==1);
}

void list_paused_protection() {
    std::atomic<int> d{0}, filler{0}; List l;
    std::atomic<Node*> source(new Node(d,123));
    std::latch ready(2), release_first(1), first_done(1), release_second(1), second_done(1);
    std::jthread first([&] {
        HazardGuard g; auto* p=g.protect(source); CHECK(p); ready.count_down(); release_first.wait();
        CHECK(p->value==123); g.reset(); first_done.count_down();
    });
    std::jthread second([&] {
        HazardGuard g; auto* p=g.protect(source); CHECK(p); ready.count_down(); release_second.wait();
        CHECK(p->value==123); g.reset(); second_done.count_down();
    });
    ready.wait(); l.retire(source.exchange(nullptr));
    for (std::size_t i=0;i<3*(reclaim_threshold-1);++i) l.retire(new Node(filler));
    CHECK(d==0 && filler==static_cast<int>(3*(reclaim_threshold-1)));
    release_first.count_down(); first_done.wait(); l.scan(); CHECK(d==0);
    release_second.count_down(); second_done.wait(); l.scan(); CHECK(d==1);
    first.join(); second.join();
}

void list_exit_buffer() {
    std::atomic<int> d{0};
    {
        List l;
        std::jthread writer([&] { for (int i=0;i<17;++i) l.retire(new Node(d)); }); writer.join();
        CHECK(d==0);
    }
    CHECK(d==17);
}

void list_reuse_buffer() {
    std::atomic<int> d{0}; List l;
    std::latch first_ready(1); std::size_t id=max_threads;
    std::jthread a([&] { id=get_hazard_owner().get_index(); first_ready.count_down(); for (int i=0;i<17;++i) l.retire(new Node(d)); });
    first_ready.wait();
    // The second worker acquires a record only after the first releases it.
    // Do not join the first before starting the second: the buffer handoff
    // must be ordered by used_'s seq_cst release/acquire, not by thread join.
    std::jthread b([&] {
        while(hazard_records[id].used_.load(std::memory_order_relaxed)) std::this_thread::yield();
        CHECK(get_hazard_owner().get_index()==id);
        CHECK(d==0); l.scan(); CHECK(d==17); l.retire(new Node(d)); l.scan(); CHECK(d==18);
    });
    b.join(); a.join();
}

void list_isolation() {
    std::atomic<int> x{0},y{0};
    {
        List a,b; a.retire(new Node(x)); b.retire(new Node(y));
        a.scan(); CHECK(x==1 && y==0); b.scan(); CHECK(y==1);
        a.retire(new Node(x)); b.retire(new Node(y));
    }
    CHECK(x==2 && y==2);
}

void list_destroy_all() {
    std::atomic<int> d{0};
    {
        List l; std::latch ready(4), release(1);
        std::vector<std::jthread> workers;
        for (int i=0;i<4;++i) workers.emplace_back([&] {
            for (int j=0;j<19;++j) l.retire(new Node(d));
            ready.count_down(); release.wait();
        });
        ready.wait(); CHECK(d==0); release.count_down();
    }
    CHECK(d==76);
}

void list_full_hazards() {
    static_assert(max_hazards==max_threads*slots_per_thread);
    static_assert(reclaim_threshold==2*max_hazards);
    std::atomic<int> protected_destroyed{0}, other_destroyed{0}; List l;
    // This thread owns one complete record; all the rest are held by workers.
    auto& owner=get_hazard_owner();
    std::array<Node*,max_hazards> nodes{};
    for (auto& p:nodes) p=new Node(protected_destroyed);
    for (std::size_t j=0;j<slots_per_thread;++j) owner.get_pointer(j).store(nodes[j]);
    std::latch ready(max_threads-1), release(1);
    std::vector<std::jthread> workers;
    for (std::size_t i=1;i<max_threads;++i) workers.emplace_back([&,i] {
        HazardOwner local;
        for (std::size_t j=0;j<slots_per_thread;++j) local.get_pointer(j).store(nodes[i*slots_per_thread+j]);
        ready.count_down(); release.wait();
    });
    ready.wait();
    for (auto p:nodes) l.retire(p);
    for (std::size_t i=0;i<max_hazards;++i) l.retire(new Node(other_destroyed));
    CHECK(protected_destroyed==0 && other_destroyed==static_cast<int>(max_hazards));
    for (std::size_t i=0;i<max_hazards;++i) l.retire(new Node(other_destroyed));
    CHECK(protected_destroyed==0 && other_destroyed==static_cast<int>(2*max_hazards));
    for (std::size_t j=0;j<slots_per_thread;++j) owner.get_pointer(j).store(nullptr);
    release.count_down(); workers.clear();
    l.scan(); CHECK(protected_destroyed==static_cast<int>(max_hazards));
}

int main(int argc,char** argv) {
    if(argc!=2) return 2;
    std::string_view name=argv[1];
    if(name=="hp.exclusive") hp_exclusive();
    else if(name=="hp.slots") hp_slots();
    else if(name=="hp.owner_reuse") hp_owner_reuse();
    else if(name=="hp.exhaustion") hp_exhaustion();
    else if(name=="list.unprotected") list_unprotected();
    else if(name=="list.protected") list_protected();
    else if(name=="list.threshold") list_threshold();
    else if(name=="list.compact") list_compact();
    else if(name=="list.shared_protection") list_shared_protection();
    else if(name=="list.paused_protection") list_paused_protection();
    else if(name=="list.exit_buffer") list_exit_buffer();
    else if(name=="list.reuse_buffer") list_reuse_buffer();
    else if(name=="list.isolation") list_isolation();
    else if(name=="list.destroy_all") list_destroy_all();
    else if(name=="list.full_hazards") list_full_hazards();
    else return 2;
    std::cout << name << " PASS\n";
    return 0;
}
