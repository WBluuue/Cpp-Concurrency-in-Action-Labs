#pragma once

#include<atomic>
#include<vector>
#include<cstddef>
#include<utility>
#include<optional>
#include<bit>
#include<stdexcept>

template<typename T>
class SPSCRingQueue
{
private:
    std::vector<std::optional<T>>slots_;

    std::size_t mask_;
    
    std::atomic<std::size_t>read_{0};
    std::atomic<std::size_t>write_{0};

public:
    explicit SPSCRingQueue(std::size_t capacity)
    {
        if(!std::has_single_bit(capacity))
        {
            throw std::runtime_error("Invalid capacity.");
        }
     
        mask_=capacity-1;
        slots_.resize(capacity);
    }

public:
    template<typename U>
    bool try_push(U&& value)
    {
        auto write=write_.load(std::memory_order_relaxed);
        auto read=read_.load(std::memory_order_acquire);

        if(write-read==mask_+1)
        {
            return false;
        }

        slots_[write&mask_].emplace(std::forward<U>(value));
        write_.store(write+1,std::memory_order_release);
        return true;
    }

    std::optional<T>try_pop()
    {
        auto write=write_.load(std::memory_order_acquire);
        auto read=read_.load(std::memory_order_relaxed);

        if(write==read)
        {
            return std::nullopt;
        }

        auto res=std::move(slots_[read&mask_]);
        slots_[read&mask_].reset();
        read_.store(read+1,std::memory_order_release);
        return res;
    }
};