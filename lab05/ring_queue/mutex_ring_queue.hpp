#pragma once

#include<mutex>
#include<vector>
#include<optional>
#include<stdexcept>
#include<bit>
#include<utility>
#include<cstddef>

template<typename T>
class MutexRingQueue
{
private:
    std::vector<std::optional<T>>slots_;

    std::size_t mask_;
    std::size_t read_{0};
    std::size_t write_{0};

    std::mutex mtx_;

public:
    explicit MutexRingQueue(std::size_t capacity)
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
        std::lock_guard lk(mtx_);

        // Full queue
        if(write_-read_==mask_+1)
        {
            return false;
        }

        slots_[write_&mask_].emplace(std::forward<U>(value));
        write_++;
        return true;
    }

    std::optional<T>try_pop()
    {
        std::lock_guard lk(mtx_);

        if(write_==read_)
        {
            return std::nullopt;
        }

        auto res=std::move(slots_[read_&mask_]);
        slots_[read_&mask_].reset();
        read_++;
        return res;
    }
};