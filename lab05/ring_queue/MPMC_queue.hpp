#pragma once

#include<atomic>
#include<vector>
#include<cstddef>
#include<utility>
#include<optional>
#include<bit>
#include<stdexcept>
#include<memory>

template<typename T>
class MPMCQueue
{
private:
    struct Slot
    {
        std::atomic<std::size_t>seq_;
        std::optional<T>data_;
    };

    std::unique_ptr<Slot[]>slots_;

    std::size_t mask_;
    
    alignas (64) std::atomic<std::size_t>read_{0};
    alignas (64) std::atomic<std::size_t>write_{0};

public:
    explicit MPMCQueue(std::size_t capacity)
    {
        if(!std::has_single_bit(capacity))
        {
            throw std::runtime_error("Invalid capacity.");
        }
     
        mask_=capacity-1;
        slots_=std::make_unique<Slot[]>(capacity);
        for(std::size_t i=0;i<capacity;i++)
        {
            slots_[i].seq_.store(i,std::memory_order_relaxed);
        }
    }

public:
    template<typename U>
    bool try_push(U&& value)
    {
        auto write=write_.load(std::memory_order_relaxed);
        Slot* slot;

        while(true)
        {
            slot=&slots_[write&mask_];

            auto seq=slot->seq_.load(std::memory_order_acquire);

            // Slot is empty -> CAS race
            if(seq==write)
            {
                // Access permission to write
                if(write_.compare_exchange_strong(write,write+1,
                    std::memory_order_relaxed))
                {
                    break;
                }
            }
            // Occupied
            else if(seq>write)
            {
                write=write_.load(std::memory_order_relaxed);
            }
            // Full queue
            else
            {
                return false;
            }
        }

        slot->data_.emplace(std::forward<U>(value));
        slot->seq_.store(write+1,std::memory_order_release);
        return true;
    }

    std::optional<T>try_pop()
    {
        auto read=read_.load(std::memory_order_relaxed);
        Slot* slot;

        while(true)
        {
            slot=&slots_[read&mask_];
            
            auto seq=slot->seq_.load(std::memory_order_acquire);

            // Slot is occupied -> CAS race
            if(seq==read+1)
            {
                if(read_.compare_exchange_strong(read,read+1,
                    std::memory_order_relaxed))
                {
                    break;
                }
            }
            // Available
            else if(seq>read+1)
            {
                read=read_.load(std::memory_order_relaxed);
            }
            // Empty queue
            else
            {
                return std::nullopt;
            }
        }

        auto res=std::move(slot->data_);
        slot->data_.reset();
        slot->seq_.store(read+mask_+1,std::memory_order_release);
        return res;
    }
};