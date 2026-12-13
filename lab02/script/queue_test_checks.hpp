#pragma once

#include <algorithm>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>

namespace queue_tests
{
inline void check(bool condition,const char* expression,const char* file,int line)
{
    if(!condition)
        throw std::runtime_error(std::string(file)+":"+std::to_string(line)+
                                 " check failed: "+expression);
}

inline void verify_transfers(const std::vector<std::size_t>& produced,
                             const std::vector<std::vector<std::size_t>>& consumed,
                             std::size_t count)
{
    const auto total=produced.size()*count;
    for(std::size_t id=0;id<produced.size();++id)
    {
        if(produced[id]!=count)
            throw std::runtime_error("Producer "+std::to_string(id)+
                                     " could not enqueue value "+std::to_string(id*count+produced[id]));
    }

    std::vector<unsigned char> seen(total);
    std::size_t consumed_count=0;
    for(std::size_t id=0;id<consumed.size();++id)
    {
        for(auto value:consumed[id])
        {
            if(value>=total)
                throw std::runtime_error("Consumer "+std::to_string(id)+
                                         " returned out-of-range value "+std::to_string(value));
            if(seen[value])
                throw std::runtime_error("Duplicate value "+std::to_string(value)+
                                         " in consumer "+std::to_string(id)+" results");
            seen[value]=1;
            ++consumed_count;
        }
    }
    if(consumed_count!=total)
    {
        const auto missing=std::find(seen.cbegin(),seen.cend(),0)-seen.cbegin();
        throw std::runtime_error("Consumed "+std::to_string(consumed_count)+
                                 " of "+std::to_string(total)+" values, first missing value "+
                                 std::to_string(missing));
    }

    // With one consumer, its result order is the dequeue order.
    if(consumed.size()==1)
    {
        std::vector<std::size_t> next_offset(produced.size());
        for(auto value:consumed.front())
        {
            const auto id=value/count;
            const auto expected=id*count+next_offset[id];
            if(value!=expected)
                throw std::runtime_error("Producer "+std::to_string(id)+
                                         " FIFO mismatch, expected "+std::to_string(expected)+
                                         ", got "+std::to_string(value));
            ++next_offset[id];
        }
    }
}
}

#define CHECK(condition) ::queue_tests::check(static_cast<bool>(condition),#condition,__FILE__,__LINE__)
