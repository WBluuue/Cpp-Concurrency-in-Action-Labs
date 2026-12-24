#pragma once

#include"hazard_pointer.hpp"

#include<array>
#include<algorithm>
#include<functional>

inline constexpr std::size_t reclaim_threshold=2*max_hazards;

template<typename T>
class RetiredList
{
private:
    struct Buffer
    {
        std::array<T*,reclaim_threshold> nodes_{};
        std::size_t size_{0};
    };

    std::array<Buffer,max_threads> buffers_{};

    Buffer& current_buffer()
    {
        return buffers_[get_hazard_owner().get_index()];
    }

    static void scan(Buffer& buffer)
    {
        std::array<const void*,max_hazards> hazards{};
        std::size_t count{0};

        for(auto& record:hazard_records)
        {
            for(auto& slot:record.pointers_)
            {
                auto p=slot.load();

                if(p)
                {
                    hazards[count++]=p;
                }
            }
        }

        auto last=hazards.begin()+count;
        std::sort(hazards.begin(),last);

        std::size_t kept=0;
        for(std::size_t i=0;i<buffer.size_;++i)
        {
            T* ptr=buffer.nodes_[i];

            if(std::binary_search(hazards.begin(),last,static_cast<const void*>(ptr)))
            {
                buffer.nodes_[kept++]=ptr;
            }
            else
            {
                delete ptr;
            }
        }

        buffer.size_=kept;
    }

public:
    RetiredList(){}

    ~RetiredList()
    {
        for(auto& buffer:buffers_)
        {
            for(std::size_t i=0;i<buffer.size_;++i)
            {
                delete buffer.nodes_[i];
            }
        }
    }

    void retire(T* ptr)
    {
        auto& buffer=current_buffer();

        buffer.nodes_[buffer.size_++]=ptr;
        if(buffer.size_==reclaim_threshold)
        {
            scan(buffer);
        }
    }

    void scan()
    {
        scan(current_buffer());
    }
};