#pragma once

#include<atomic>
#include<array>
#include<cstddef>
#include<stdexcept>

inline constexpr std::size_t slots_per_thread=3;
inline constexpr std::size_t max_threads=64;
inline constexpr std::size_t max_hazards=max_threads*slots_per_thread;

struct HazardRecord
{
    std::atomic<bool>used_{false};
    std::array<std::atomic<void*>,slots_per_thread>pointers_{};
};

inline HazardRecord hazard_records[max_threads];

class HazardOwner
{
private:
    HazardRecord* record_{nullptr};

public:
    explicit HazardOwner()
    {
        for(auto& record:hazard_records)
        {
            bool exp_status{false};
            if(record.used_.compare_exchange_strong(
                exp_status,true
            ))
            {
                record_=&record;
                return ;
            }
        }
        throw std::runtime_error("No available hazard record");
    }

    ~HazardOwner()
    {
        for(auto &slot:record_->pointers_)
        {
            slot.store(nullptr);
        }
        record_->used_.store(false);
    }

public:
    std::atomic<void*>& get_pointer(std::size_t index)
    {
        return record_->pointers_[index];
    }

    std::size_t get_index() const noexcept
    {
        return record_-hazard_records;
    }
};

inline HazardOwner& get_hazard_owner()
{
    thread_local static HazardOwner owner;
    return owner;
}

class HazardGuard
{
private:
    std::atomic<void*>& pointer_;

public:
    explicit HazardGuard(std::size_t index=0)
        :pointer_{get_hazard_owner().get_pointer(index)}
    {}

    ~HazardGuard()
    {
        reset();
    }

    template<typename T>
    T* protect(const std::atomic<T*>& source)
    {
        auto old_source=source.load();
        while(true)
        {
            pointer_.store(old_source);

            auto cur_source=source.load();
            if(cur_source==old_source)
            {
                return cur_source;
            }

            old_source=cur_source;
        }
    }

    void publish(void* ptr) noexcept
    {
        pointer_.store(ptr);
    }

    void reset()
    {
        pointer_.store(nullptr);
    }
};

inline bool is_hazard(const void* ptr)
{
    for(auto& record:hazard_records)
    {
        for(auto& slot:record.pointers_)
        {
            if(ptr==slot.load())
            {
                return true;
            }
        }
    }
    return false;
}