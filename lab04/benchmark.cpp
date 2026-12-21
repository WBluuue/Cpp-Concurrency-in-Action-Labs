#include "counters.hpp"

#include <algorithm>
#include <atomic>
#include <barrier>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <numeric>
#include <pthread.h>
#include <sched.h>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace
{
using u64=std::uint64_t;
using Clock=std::chrono::steady_clock;

u64 number(std::string_view s)
{
    u64 value{};
    const auto [end,error]=std::from_chars(s.data(),s.data()+s.size(),value);
    if(error!=std::errc{}||end!=s.data()+s.size())
        throw std::invalid_argument("invalid integer");
    return value;
}

void pin(int cpu)
{
    cpu_set_t mask;
    CPU_ZERO(&mask);
    CPU_SET(cpu,&mask);
    int error=pthread_setaffinity_np(pthread_self(),sizeof(mask),&mask);
    if(!error)
        error=pthread_getaffinity_np(pthread_self(),sizeof(mask),&mask);
    if(error||CPU_COUNT(&mask)!=1||!CPU_ISSET(cpu,&mask))
    {
        std::cerr<<"affinity failed for CPU "<<cpu<<" error="<<error<<'\n';
        std::abort();
    }
}

int parse_cpu(std::string_view s)
{
    const auto cpu=number(s);
    cpu_set_t allowed;
    if(cpu>=CPU_SETSIZE||sched_getaffinity(0,sizeof(allowed),&allowed)||!CPU_ISSET(cpu,&allowed))
        throw std::invalid_argument("CPU not allowed");
    return static_cast<int>(cpu);
}

u64 total_updates(const std::vector<u64>& quotas)
{
    u64 total=0;
    for(auto n:quotas)
    {
        if(n>std::numeric_limits<u64>::max()-total)
            throw std::invalid_argument("update count overflow");
        total+=n;
    }
    return total;
}

struct Options
{
    std::string mode,counter,read_kind;
    u64 threshold{},updates{},interval_ns{};
    int reader_cpu=-1;
    std::vector<int> cpus;
};

struct Sample
{
    Clock::time_point end;
    double latency_ns;
};

struct Measurement
{
    double seconds=0;
    std::vector<Sample> reads;
};

template<typename Counter>
Measurement run_updates(Counter& counter,const Options& options,const std::vector<u64>& quotas,bool timed)
{
    const bool has_reader=options.reader_cpu>=0;
    std::atomic<bool> stopped{false};
    Clock::time_point begin,end;
    std::barrier start(static_cast<std::ptrdiff_t>(quotas.size()+has_reader),[&]() noexcept
    {
        if(timed)begin=Clock::now();
    });
    std::barrier finish(static_cast<std::ptrdiff_t>(quotas.size()),[&]() noexcept
    {
        if(timed)end=Clock::now();
        stopped.store(true,std::memory_order_release);
    });
    Measurement result;
    if(has_reader)result.reads.reserve(65536);
    std::vector<std::thread> workers;
    workers.reserve(quotas.size());
    for(std::size_t id=0;id<quotas.size();++id)
    {
        workers.emplace_back([&,id]
        {
            pin(options.cpus[id]);
            start.arrive_and_wait();
            for(u64 i=0;i<quotas[id];++i)counter.update(id);
            finish.arrive_and_wait();
        });
    }
    std::thread reader;
    if(has_reader)
    {
        reader=std::thread([&]
        {
            pin(options.reader_cpu);
            start.arrive_and_wait();
            auto next=Clock::now();
            u64 checksum=0;
            while(!stopped.load(std::memory_order_acquire))
            {
                const auto before=Clock::now();
                const auto value=options.read_kind=="exact"?counter.get_exact():counter.get();
                const auto after=Clock::now();
                checksum^=value;
                result.reads.push_back({after,std::chrono::duration<double,std::nano>(after-before).count()});
                if(options.interval_ns)
                {
                    next=std::max(next+std::chrono::nanoseconds(options.interval_ns),after);
                    std::this_thread::sleep_until(next);
                }
            }
            // Keep the observed values live without printing inside the measurement window.
            if(checksum==std::numeric_limits<u64>::max())std::cerr<<"reader checksum="<<checksum<<'\n';
        });
    }
    for(auto& worker:workers)worker.join();
    if(reader.joinable())reader.join();
    if(timed)
    {
        result.seconds=std::chrono::duration<double>(end-begin).count();
        while(!result.reads.empty()&&result.reads.back().end>end)result.reads.pop_back();
    }
    return result;
}

template<typename Counter>
void verify(Counter& counter,const std::vector<u64>& quotas,u64 threshold)
{
    const auto expected=total_updates(quotas);
    u64 published=0;
    for(auto n:quotas)published+=n/threshold*threshold;
    const auto actual=counter.get_exact();
    const auto approximate=counter.get();
    if(actual!=expected||approximate!=published)
        throw std::runtime_error("count mismatch expected="+std::to_string(expected)+
                                 " actual="+std::to_string(actual)+" published="+
                                 std::to_string(approximate)+" expected published="+std::to_string(published));
}

template<typename Counter,typename Make>
void exercise(const Options& opt,Make make,u64 effective_threshold)
{
    if(opt.mode=="accuracy")
    {
        std::string line;
        while(std::getline(std::cin,line))
        {
            std::istringstream input(line);
            std::vector<u64> quotas;
            u64 count;
            while(input>>count)quotas.push_back(count);
            if(quotas.size()!=opt.cpus.size()||!input.eof())throw std::invalid_argument("invalid accuracy quotas");
            auto counter=make();
            run_updates(*counter,opt,quotas,false);
            verify(*counter,quotas,effective_threshold);
            std::cout<<counter->get()<<','<<counter->get_exact()<<'\n';
        }
        return;
    }
    const std::vector<u64> quotas(opt.cpus.size(),opt.updates);
    const auto total=total_updates(quotas);
    auto counter=make();
    auto result=run_updates(*counter,opt,quotas,true);
    verify(*counter,quotas,effective_threshold);
    if(result.seconds<=0)throw std::runtime_error("invalid elapsed time");
    std::vector<double> latencies;
    latencies.reserve(result.reads.size());
    for(auto sample:result.reads)latencies.push_back(sample.latency_ns);
    std::sort(latencies.begin(),latencies.end());
    std::cout<<std::setprecision(17)<<result.seconds<<','<<total<<','<<counter->get_exact()<<','
             <<counter->get()<<','<<latencies.size()<<',';
    if(latencies.empty())std::cout<<",";
    else
    {
        const auto mean=std::accumulate(latencies.begin(),latencies.end(),0.0)/latencies.size();
        const auto p95=latencies[(95*latencies.size()+99)/100-1];
        std::cout<<mean<<','<<p95;
    }
    std::cout<<'\n';
}

template<std::size_t N>
void dispatch(const Options& opt)
{
    if(opt.counter=="C1")exercise<global_mutex_counter>(opt,[]{return std::make_unique<global_mutex_counter>();},1);
    else if(opt.counter=="C2")exercise<global_atomic_counter>(opt,[]{return std::make_unique<global_atomic_counter>();},1);
    else if(opt.counter=="C3")exercise<shared_counter<N>>(opt,[]{return std::make_unique<shared_counter<N>>();},1);
    else if(opt.counter=="C4")exercise<padded_shared_counter<N>>(opt,[]{return std::make_unique<padded_shared_counter<N>>();},1);
    else if(opt.counter=="C5")exercise<approximate_counter<N>>(opt,[&]{return std::make_unique<approximate_counter<N>>(opt.threshold);},opt.threshold);
    else if(opt.counter=="C6")exercise<padded_approximate_counter<N>>(opt,[&]{return std::make_unique<padded_approximate_counter<N>>(opt.threshold);},opt.threshold);
    else throw std::invalid_argument("unknown counter");
}
}

int main(int argc,char** argv)
{
    try
    {
        if(argc<9)throw std::invalid_argument("usage: counter_bench update|accuracy|read C1..C6 threshold updates read_kind interval_ns reader_cpu CPU [CPU ...]");
        Options opt;
        opt.mode=argv[1];opt.counter=argv[2];opt.threshold=number(argv[3]);opt.updates=number(argv[4]);
        opt.read_kind=argv[5];opt.interval_ns=number(argv[6]);
        if(opt.mode=="read")opt.reader_cpu=parse_cpu(argv[7]);
        else if(std::string_view(argv[7])!="-")throw std::invalid_argument("unexpected reader CPU");
        if(opt.mode!="update"&&opt.mode!="accuracy"&&opt.mode!="read")throw std::invalid_argument("unknown mode");
        if(!opt.threshold||(opt.mode!="accuracy"&&!opt.updates)||
           (opt.mode=="read"&&opt.read_kind!="get"&&opt.read_kind!="exact")||
           opt.interval_ns>1'000'000'000)throw std::invalid_argument("invalid workload");
        for(int i=8;i<argc;++i)opt.cpus.push_back(parse_cpu(argv[i]));
        if(std::find(opt.cpus.begin(),opt.cpus.end(),opt.reader_cpu)!=opt.cpus.end())
            throw std::invalid_argument("reader CPU overlaps updater");
        switch(opt.cpus.size())
        {
            case 1:dispatch<1>(opt);break;
            case 2:dispatch<2>(opt);break;
            case 4:dispatch<4>(opt);break;
            case 8:dispatch<8>(opt);break;
            case 16:dispatch<16>(opt);break;
            case 24:dispatch<24>(opt);break;
            case 32:dispatch<32>(opt);break;
            default:throw std::invalid_argument("unsupported worker count");
        }
    }
    catch(const std::exception& error)
    {
        std::cerr<<error.what()<<'\n';
        return 1;
    }
}
