#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <immintrin.h>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>
#include <charconv>
#include <string_view>
#include <stdexcept>

#include "spinlock.hpp"

using u64=std::uint64_t;
using Clock=std::chrono::steady_clock;

void burn(u64& x,u64 rounds)
{
    if(!rounds)return;

    asm volatile("" : "+r"(x) :: "memory");

    for(u64 i=0;i<rounds;i++)
    {
        x^=x<<13;
        x^=x>>7;
        x^=x<<17;
    }

    asm volatile("" : "+r"(x) :: "memory");
}

template<class Lock>
void bench(std::string_view mode,int n,u64 total,
           u64 inside,u64 outside)
{
    alignas(64) Lock lock;
    alignas(64) u64 count=0;

    Clock::time_point begin,end;

    std::barrier start(n+1,[&]() noexcept
    {
        begin=Clock::now();
    });

    std::barrier finish(n+1,[&]() noexcept
    {
        end=Clock::now();
    });

    std::vector<std::thread> threads;
    std::vector<u64> checksums(n);

    threads.reserve(n);

    for(int id=0;id<n;id++)
    {
        u64 ops=total/n+(static_cast<u64>(id)<total%n);

        threads.emplace_back([&,id,ops]
        {
            u64 x=id+1;

            start.arrive_and_wait();

            for(u64 i=0;i<ops;i++)
            {
                burn(x,outside);

                {
                    std::lock_guard guard(lock);

                    count++;

                    burn(x,inside);
                }
            }

            checksums[id]=x;

            finish.arrive_and_wait();
        });
    }

    start.arrive_and_wait();
    finish.arrive_and_wait();

    for(auto& t:threads)
        t.join();

    if(count!=total)
        throw std::runtime_error("incorrect count");

    u64 checksum=0;

    for(auto x:checksums)
        checksum^=x;

    double sec=
        std::chrono::duration<double>(end-begin).count();

    std::cout<<std::fixed<<std::setprecision(3)
             <<"mode="<<mode
             <<" threads="<<n
             <<" ops="<<count
             <<" inside="<<inside
             <<" outside="<<outside<<'\n'
             <<"elapsed="<<sec*1000<<" ms\n"
             <<"ns/op="<<sec*1e9/total<<'\n'
             <<"throughput="<<total/sec/1e6<<" Mops/s\n"
             <<"checksum="<<checksum<<'\n';
}

u64 parse(std::string_view s)
{
    u64 x{};

    auto [p,ec]=
        std::from_chars(s.data(),s.data()+s.size(),x);

    if(ec!=std::errc{}||p!=s.data()+s.size())
        throw std::runtime_error("invalid integer");

    return x;
}

int main(int argc,char** argv)
{
    try
    {
        if(argc<4||argc>6)
            throw std::runtime_error(
                "usage: bench mutex|tas|ttas|pause "
                "threads total [inside] [outside]");

        std::string_view mode=argv[1];

        u64 n=parse(argv[2]);
        u64 total=parse(argv[3]);

        u64 inside=argc>=5?parse(argv[4]):0;
        u64 outside=argc>=6?parse(argv[5]):0;

        if(n==0||n>256||total<n)
            throw std::runtime_error("invalid threads or total");

        if(mode=="mutex")
            bench<std::mutex>(mode,n,total,inside,outside);
        else if(mode=="tas")
            bench<TAS>(mode,n,total,inside,outside);
        else if(mode=="ttas")
            bench<TTAS>(mode,n,total,inside,outside);
        else if(mode=="pause")
            bench<TTASPause>(mode,n,total,inside,outside);
        else
            throw std::runtime_error("invalid mode");
    }
    catch(const std::exception& e)
    {
        std::cerr<<e.what()<<'\n';
        return 1;
    }
}