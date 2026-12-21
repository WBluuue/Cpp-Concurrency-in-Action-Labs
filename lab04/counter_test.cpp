#include "counters.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <latch>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

namespace
{
using u64=std::uint64_t;
constexpr std::size_t shards=4;
using ShardCounts=std::array<u64,shards>;

void check(bool result,const char* expression,int line)
{
    if(!result)
        throw std::runtime_error(std::string(expression)+" failed at line "+std::to_string(line));
}

#define CHECK(condition) check(static_cast<bool>(condition),#condition,__LINE__)

void expect_equal(u64 actual,u64 expected,std::string_view name)
{
    if(actual!=expected)
        throw std::runtime_error(std::string(name)+": expected "+std::to_string(expected)+
                                 ", got "+std::to_string(actual));
}

// Only called while updates are stopped. A threshold of one also describes
// the global and sharded counters, where every update is immediately counted.
template<typename Counter>
void verify_at_rest(const Counter& counter,const ShardCounts& counts,u64 threshold)
{
    u64 published=0;
    for(u64 count:counts)
        published+=(count/threshold)*threshold;
    const u64 total=std::accumulate(counts.begin(),counts.end(),u64{0});
    const u64 value=counter.get();
    const u64 exact=counter.get_exact();

    expect_equal(value,published,"get()");
    expect_equal(exact,total,"exact count");
    CHECK(exact>=value);
    CHECK(exact-value<=shards*(threshold-1));
    // Exact reads must not publish residuals.
    expect_equal(counter.get(),published,"get() after exact read");
}

struct Job
{
    std::size_t shard;
    u64 count;
};
using Jobs=std::array<Job,4>;

template<typename Counter>
void perform_updates(Counter& counter,Job job)
{
    for(u64 i=0;i<job.count;++i)
        counter.update(job.shard);
}

template<typename Counter>
void test_parallel(Counter& counter,const Jobs& jobs,u64 threshold,bool sample_during_updates=false)
{
    ShardCounts expected{};
    for(const auto& job:jobs)
        expected[job.shard]+=job.count;
    const u64 total=std::accumulate(expected.begin(),expected.end(),u64{0});

    constexpr std::size_t reader_count=2;
    std::latch start(static_cast<std::ptrdiff_t>(jobs.size()+
                                                (sample_during_updates?reader_count:0)));
    std::latch finished(static_cast<std::ptrdiff_t>(jobs.size()));
    std::array<std::exception_ptr,reader_count> reader_errors{};
    std::array<std::jthread,4> writers;
    std::array<std::jthread,reader_count> readers;
    const Counter& observer=counter;

    for(std::size_t i=0;i<writers.size();++i)
    {
        writers[i]=std::jthread([&,i]
        {
            start.arrive_and_wait();
            perform_updates(counter,jobs[i]);
            finished.count_down();
        });
    }
    if(sample_during_updates)
    {
        for(std::size_t i=0;i<readers.size();++i)
        {
            readers[i]=std::jthread([&,i]
            {
                start.arrive_and_wait();
                try
                {
                    u64 previous=0,previous_exact=0;
                    std::size_t samples=0;
                    do
                    {
                        const u64 value=observer.get();
                        const u64 exact=observer.get_exact();
                        // Two independent reading sequences, not one snapshot.
                        CHECK(value>=previous);
                        CHECK(exact>=previous_exact);
                        CHECK(value<=total);
                        CHECK(exact<=total);
                        previous=value;
                        previous_exact=exact;
                        ++samples;
                        std::this_thread::yield();
                    }
                    while(samples<128||!finished.try_wait());
                }
                catch(...)
                {
                    reader_errors[i]=std::current_exception();
                }
            });
        }
    }
    for(auto& writer:writers)
        writer.join();
    for(auto& reader:readers)
        if(reader.joinable())
            reader.join();
    for(const auto& error:reader_errors)
        if(error)
            std::rethrow_exception(error);

    verify_at_rest(counter,expected,threshold);
}

struct Runner
{
    int passed=0,failed=0;

    template<typename Test>
    void run(const std::string& name,Test test)
    {
        std::cout<<name<<" ... "<<std::flush;
        try
        {
            test();
            ++passed;
            std::cout<<"PASS\n";
        }
        catch(const std::exception& error)
        {
            ++failed;
            std::cout<<"FAIL: "<<error.what()<<'\n';
        }
    }

    int result() const
    {
        std::cout<<passed<<" passed, "<<failed<<" failed\n";
        return failed?1:0;
    }
};

template<typename Make>
void run_common_cases(Runner& runner,std::string_view name,Make make,u64 threshold=1)
{
    auto run=[&](std::string_view scenario,auto test)
    {
        runner.run(std::string(name)+" / "+std::string(scenario),[&]
        {
            // Heap allocation lets TSan track each counter's storage lifetime.
            auto counter=make();
            test(*counter);
        });
    };

    run("initial",[&](auto& counter)
    {
        verify_at_rest(counter,{},threshold);
    });
    run("single worker",[&](auto& counter)
    {
        perform_updates(counter,{0,1003});
        verify_at_rest(counter,{1003,0,0,0},threshold);
    });
    run("individual shards",[&](auto& counter)
    {
        const ShardCounts quotas{0,3,4,9};
        ShardCounts expected{};
        for(std::size_t id=0;id<shards;++id)
        {
            perform_updates(counter,{id,quotas[id]});
            expected[id]=quotas[id];
            verify_at_rest(counter,expected,threshold);
        }
    });
    run("parallel distinct shards",[&](auto& counter)
    {
        test_parallel(counter,{{{0,10'003},{1,20'007},{2,17'011},{3,14'009}}},threshold);
    });
    run("parallel shared shard",[&](auto& counter)
    {
        test_parallel(counter,{{{2,10'003},{2,20'007},{2,17'011},{2,14'009}}},threshold);
    });
    run("parallel reads and updates",[&](auto& counter)
    {
        test_parallel(counter,{{{0,20'003},{0,20'007},{2,17'011},{3,14'009}}},threshold,true);
    });
}

template<typename Counter>
void run_threshold_cases(Runner& runner,std::string_view name)
{
    constexpr u64 thresholds[]{1,2,3,17,1024};
    for(u64 t:thresholds)
    {
        runner.run(std::string(name)+" / threshold="+std::to_string(t),[&]
        {
            auto boundary=std::make_unique<Counter>(t);
            perform_updates(*boundary,{0,t-1});
            verify_at_rest(*boundary,{t-1,0,0,0},t);
            boundary->update(0);
            verify_at_rest(*boundary,{t,0,0,0},t);
            perform_updates(*boundary,{0,2*t+t/2});
            perform_updates(*boundary,{1,t-1});
            perform_updates(*boundary,{2,t+1});
            verify_at_rest(*boundary,{3*t+t/2,t-1,t+1,0},t);

            auto max_residual=std::make_unique<Counter>(t);
            for(std::size_t id=0;id<shards;++id)
                perform_updates(*max_residual,{id,t-1});
            verify_at_rest(*max_residual,{t-1,t-1,t-1,t-1},t);

            auto contested=std::make_unique<Counter>(t);
            test_parallel(*contested,{{{1,3*t+1},{1,2*t+2},{1,t-1},{3,t+3}}},t,true);
        });
    }
}

template<typename Plain,typename Padded>
void check_padded_layout()
{
    CHECK(alignof(Padded)>=64);
    CHECK(sizeof(Padded)%64==0);
    CHECK(sizeof(Padded)>=sizeof(Plain));
}

void run_global_and_shared_tests(Runner& runner)
{
    run_common_cases(runner,"C1 global mutex",[]{ return std::make_unique<global_mutex_counter>(); });
    run_common_cases(runner,"C2 global atomic",[]{ return std::make_unique<global_atomic_counter>(); });
    run_common_cases(runner,"C3 sharded",[]{ return std::make_unique<shared_counter<shards>>(); });
    run_common_cases(runner,"C4 padded sharded",[]{ return std::make_unique<padded_shared_counter<shards>>(); });
    runner.run("C4 / padded layout",[]{ check_padded_layout<shared_counter<shards>,
                                                         padded_shared_counter<shards>>(); });
}

void run_approximate_tests(Runner& runner)
{
    run_common_cases(runner,"C5 approximate",[]{ return std::make_unique<approximate_counter<shards>>(7); },7);
    run_common_cases(runner,"C6 padded approximate",[]{ return std::make_unique<padded_approximate_counter<shards>>(7); },7);
    run_threshold_cases<approximate_counter<shards>>(runner,"C5 approximate");
    run_threshold_cases<padded_approximate_counter<shards>>(runner,"C6 padded approximate");
    runner.run("C6 / padded layout",[]{ check_padded_layout<approximate_counter<shards>,
                                                         padded_approximate_counter<shards>>(); });
}
}

int main()
{
    Runner runner;
    run_global_and_shared_tests(runner);
    run_approximate_tests(runner);
    return runner.result();
}
