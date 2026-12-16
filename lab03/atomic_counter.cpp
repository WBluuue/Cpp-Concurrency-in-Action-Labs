#include "common.hpp"
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace std;
using enum memory_order;

enum class Mode{Mutex,AddRelaxed,AddAcqRel,AddSC,CASRelaxed,CASSC};

template<Mode M>
void run(const char* name,uint64_t total,const vector<int>& cpus)
{
    mutex m;
    uint64_t plain=0;
    atomic<uint64_t> count{0};
    using Clock=chrono::steady_clock;
    Clock::time_point begin,end;
    barrier start(cpus.size()+1,[&]() noexcept{begin=Clock::now();});
    barrier finish(cpus.size()+1,[&]() noexcept{end=Clock::now();});
    vector<thread> workers;

    for(size_t i=0;i<cpus.size();++i)
    {
        uint64_t n=total/cpus.size()+(i<total%cpus.size());
        workers.emplace_back([&,i,n]
        {
            pin_to_cpu(cpus[i]);
            start.arrive_and_wait();
            for(uint64_t j=0;j<n;++j)
            {
                if constexpr(M==Mode::Mutex)
                {
                    lock_guard guard(m);
                    ++plain;
                }
                else if constexpr(M==Mode::AddRelaxed)
                    count.fetch_add(1,relaxed);
                else if constexpr(M==Mode::AddAcqRel)
                    count.fetch_add(1,acq_rel);
                else if constexpr(M==Mode::AddSC)
                    count.fetch_add(1,seq_cst);
                else
                {
                    constexpr auto order=M==Mode::CASRelaxed?relaxed:seq_cst;
                    auto expected=count.load(relaxed);
                    while(!count.compare_exchange_weak(expected,expected+1,order,order)){}
                }
            }
            finish.arrive_and_wait();
        });
    }
    start.arrive_and_wait();
    finish.arrive_and_wait();
    for(auto& t:workers)t.join();
    uint64_t result=M==Mode::Mutex?plain:count.load(relaxed);
    if(result!=total)
    {
        cerr<<"Wrong result: "<<result<<" expected "<<total<<'\n';
        abort();
    }
    double seconds=chrono::duration<double>(end-begin).count();
    cout<<left<<setw(14)<<name<<" result="<<result
        <<fixed<<setprecision(2)<<" ns/op="<<seconds*1e9/total
        <<" Mops/s="<<total/seconds/1e6<<'\n';
}

int main(int argc,char** argv)
{
    if(argc<4)
    {
        cerr<<"Usage: "<<argv[0]<<" MODE TOTAL CPU [CPU ...]\n";
        return 1;
    }
    string mode=argv[1];
    uint64_t total=stoull(argv[2]);
    if(!total)return 1;
    vector<int> cpus;
    for(int i=3;i<argc;++i)cpus.push_back(stoi(argv[i]));
    bool matched=false;
#define RUN(label,value) \
    if(mode=="all"||mode==label){run<Mode::value>(label,total,cpus);matched=true;}
    RUN("mutex",Mutex)
    RUN("add-relaxed",AddRelaxed)
    RUN("add-acq-rel",AddAcqRel)
    RUN("add-sc",AddSC)
    RUN("cas-relaxed",CASRelaxed)
    RUN("cas-sc",CASSC)
#undef RUN
    if(!matched){cerr<<"Unknown mode\n";return 1;}
}
