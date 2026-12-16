#pragma once
#include <pthread.h>
#include <sched.h>
#include <cstdio>
#include <cstdlib>

inline void pin_to_cpu(int cpu)
{
    if(cpu<0||cpu>=CPU_SETSIZE)
    {
        std::fprintf(stderr,"Invalid CPU: %d\n",cpu);
        std::abort();
    }
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu,&set);
    int err=pthread_setaffinity_np(pthread_self(),sizeof(set),&set);
    if(err)
    {
        std::fprintf(stderr,"Cannot pin to CPU %d: error %d\n",cpu,err);
        std::abort();
    }
}
