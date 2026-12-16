#include <atomic>

std::atomic<int> x{0};
using enum std::memory_order;

#define LOAD(name,order) \
extern "C" int load_##name(){return x.load(order);}
#define STORE(name,order) \
extern "C" void store_##name(int v){x.store(v,order);}
#define ADD(name,order) \
extern "C" int add_##name(){return x.fetch_add(1,order);}
#define CAS(name,success,failure) \
extern "C" bool cas_##name(int& expected,int desired) \
{return x.compare_exchange_weak(expected,desired,success,failure);}
#define FENCE(name,order) \
extern "C" void fence_##name(){std::atomic_thread_fence(order);}

LOAD(relaxed,relaxed)
LOAD(acquire,acquire)
LOAD(sc,seq_cst)
STORE(relaxed,relaxed)
STORE(release,release)
STORE(sc,seq_cst)
ADD(relaxed,relaxed)
ADD(acq_rel,acq_rel)
ADD(sc,seq_cst)
CAS(relaxed,relaxed,relaxed)
CAS(acq_rel,acq_rel,acquire)
CAS(sc,seq_cst,seq_cst)
FENCE(acquire,acquire)
FENCE(release,release)
FENCE(acq_rel,acq_rel)
FENCE(sc,seq_cst)
