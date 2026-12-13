#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <exception>
#include <iomanip>
#include <iostream>
#include <latch>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include "bounded_blocking_queue.hpp"
#include "semaphore_blocking_queue.hpp"

namespace
{
using u64=std::uint64_t;
using Clock=std::chrono::steady_clock;

struct ConsumerResult
{
    u64 count=0;
    u64 checksum=0;
};

template<typename Integer>
Integer parse_positive(std::string_view text,std::string_view name)
{
    Integer value{};
    const auto [end,err]=std::from_chars(text.data(),text.data()+text.size(),value);
    if(err!=std::errc{}||end!=text.data()+text.size()||value==0)
        throw std::invalid_argument(std::string(name)+" must be a positive integer in range");
    return value;
}

std::chrono::nanoseconds process_cpu_time()
{
    timespec now{};
    if(::clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&now)!=0)
        throw std::system_error(errno,std::generic_category(),"clock_gettime");
    return std::chrono::seconds(now.tv_sec)+std::chrono::nanoseconds(now.tv_nsec);
}

template<typename Queue>
void benchmark(std::string_view implementation,std::size_t producers,std::size_t consumers,
               std::size_t capacity,u64 total)
{
    const u64 per_producer=total/producers;
    const u64 per_consumer=total/consumers;
    const auto worker_count=static_cast<std::ptrdiff_t>(producers+consumers);
    Queue queue(capacity);
    std::latch ready(worker_count),start(1),done(worker_count);
    std::vector<u64> produced(producers);
    std::vector<ConsumerResult> consumed(consumers);
    bool running=false;
    std::vector<std::jthread> workers;
    workers.reserve(producers+consumers);

    auto wait_for_start=[&]
    {
        ready.count_down();
        start.wait();
        return running;
    };

    Clock::time_point wall_begin;
    std::chrono::nanoseconds cpu_begin;
    try
    {
        for(std::size_t id=0;id<producers;++id)
        {
            workers.emplace_back([&,id]
            {
                const u64 first=id*per_producer;
                u64 pushed=0;
                if(!wait_for_start())
                    return;

                for(;pushed<per_producer;++pushed)
                {
                    if(!queue.push(first+pushed))
                        break;
                }
                produced[id]=pushed;
                done.count_down();
            });
        }
        for(std::size_t id=0;id<consumers;++id)
        {
            workers.emplace_back([&,id]
            {
                ConsumerResult result;
                if(!wait_for_start())
                    return;

                for(;result.count<per_consumer;++result.count)
                {
                    const auto item=queue.wait_and_pop();
                    if(!item)
                        break;
                    result.checksum+=*item;
                }
                consumed[id]=result;
                done.count_down();
            });
        }

        ready.wait();
        wall_begin=Clock::now();
        cpu_begin=process_cpu_time();
    }
    catch(...)
    {
        start.count_down();
        throw;
    }

    running=true;
    start.count_down();
    done.wait();
    const auto cpu_end=process_cpu_time();
    const auto wall_end=Clock::now();

    for(auto& worker:workers)
        worker.join();

    u64 pushed=0,popped=0,checksum=0;
    for(auto count:produced)
        pushed+=count;
    for(const auto& result:consumed)
    {
        popped+=result.count;
        checksum+=result.checksum;
    }
    if(pushed!=total||popped!=total)
        throw std::runtime_error("expected "+std::to_string(total)+" transfers, pushed "+
                                 std::to_string(pushed)+", popped "+std::to_string(popped));

    // Sum [0,total) modulo 2^64, dividing the even factor first.
    const u64 expected_checksum=total%2==0 ? (total/2)*(total-1) : total*((total-1)/2);
    if(checksum!=expected_checksum)
        throw std::runtime_error("checksum expected "+std::to_string(expected_checksum)+
                                 ", got "+std::to_string(checksum));
    if(!queue.empty())
        throw std::runtime_error("queue is not empty after transfer");

    const double wall_seconds=std::chrono::duration<double>(wall_end-wall_begin).count();
    const double cpu_seconds=std::chrono::duration<double>(cpu_end-cpu_begin).count();
    if(wall_seconds<=0||cpu_seconds<0)
        throw std::runtime_error("invalid elapsed time");

    std::cout<<"implementation,producers,consumers,capacity,total_items,wall_time_ms,"
               "cpu_time_ms,throughput_items_per_sec,average_cpu_cores\n"
             <<std::fixed<<std::setprecision(6)
             <<implementation<<','<<producers<<','<<consumers<<','<<capacity<<','<<total<<','
             <<wall_seconds*1000<<','<<cpu_seconds*1000<<','<<popped/wall_seconds<<','
             <<cpu_seconds/wall_seconds<<'\n';
}
}

int main(int argc,char** argv)
{
    try
    {
        if(argc!=5&&argc!=6)
            throw std::invalid_argument(
                "usage: bench <producers> <consumers> <capacity> <total_items> [cv_queue|semaphore_queue]");

        const auto producers=parse_positive<std::size_t>(argv[1],"producers");
        const auto consumers=parse_positive<std::size_t>(argv[2],"consumers");
        const auto capacity=parse_positive<std::size_t>(argv[3],"capacity");
        const auto total=parse_positive<u64>(argv[4],"total_items");
        const auto max_workers=static_cast<std::size_t>(std::latch::max());
        if(producers>max_workers||consumers>max_workers-producers)
            throw std::invalid_argument("thread count exceeds latch limit");
        if(total%producers!=0||total%consumers!=0)
            throw std::invalid_argument("total_items must be divisible by producers and consumers");

        const std::string_view implementation=argc==6 ? argv[5] : "cv_queue";
        if(implementation=="cv_queue")
            benchmark<BoundedBlockingQueue<u64>>(implementation,producers,consumers,capacity,total);
        else if(implementation=="semaphore_queue")
            benchmark<SemaphoreBlockingQueue<u64>>(implementation,producers,consumers,capacity,total);
        else
            throw std::invalid_argument("unknown queue implementation");
    }
    catch(const std::exception& error)
    {
        std::cerr<<error.what()<<'\n';
        return 1;
    }
}
