# Create independent test copies. Only the initial-state seed and the
# observation callbacks differ from the production source.
file(READ "${INPUT}" source)
function(insert_hook anchor replacement)
    string(FIND "${source}" "${anchor}" position)
    if(position EQUAL -1)
        message(FATAL_ERROR "Ring queue instrumentation anchor missing: ${anchor}")
    endif()
    string(REPLACE "${anchor}" "${replacement}" source "${source}")
    set(source "${source}" PARENT_SCOPE)
endfunction()

string(REPLACE "${CLASS}" "Instrumented${CLASS}" source "${source}")
set(constructor "    explicit Instrumented${CLASS}(std::size_t capacity)")
if(CLASS STREQUAL "MPMCQueue")
    set(seed [=[    void seed_empty(std::size_t position)
    {
        read_.store(position,std::memory_order_relaxed);
        write_.store(position,std::memory_order_relaxed);
        for(std::size_t i=0;i<=mask_;++i)
            slots_[i].seq_.store(position+((i-(position&mask_))&mask_),std::memory_order_relaxed);
    }
]=])
    insert_hook("slot=&slots_[write&mask_];"
                "ring_hooks::push_iteration(write);\n            slot=&slots_[write&mask_];")
    insert_hook("slot=&slots_[read&mask_];"
                "ring_hooks::pop_iteration(read);\n            slot=&slots_[read&mask_];")
    insert_hook("if(write_.compare_exchange_strong(write,write+1,"
                "ring_hooks::before_push_cas(write);\n                if(write_.compare_exchange_strong(write,write+1,")
    insert_hook("if(read_.compare_exchange_strong(read,read+1,"
                "ring_hooks::before_pop_cas(read);\n                if(read_.compare_exchange_strong(read,read+1,")
elseif(CLASS STREQUAL "MutexRingQueue")
    set(seed [=[    void seed_empty(std::size_t position)
    {
        read_=position;
        write_=position;
    }
]=])
else()
    set(seed [=[    void seed_empty(std::size_t position)
    {
        read_.store(position,std::memory_order_relaxed);
        write_.store(position,std::memory_order_relaxed);
]=])
    if(CLASS STREQUAL "CacheLineUpQueue")
        string(APPEND seed "        cached_read_=position;\n        cached_write_=position;\n")
    endif()
    string(APPEND seed "    }\n")
endif()
insert_hook("${constructor}" "${seed}\n${constructor}")
file(WRITE "${OUTPUT}" "${source}")
