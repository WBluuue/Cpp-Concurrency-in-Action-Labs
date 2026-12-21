#pragma once

#include<mutex>
#include<atomic>
#include<array>
#include<cstdint>
#include<cstddef>

class global_mutex_counter
{
private:
    std::uint64_t counter{0};
    mutable std::mutex mtx;

public:
    global_mutex_counter(){}

    void update(std::size_t) 
    {
        std::lock_guard lk(mtx);
        counter++;
    }

    std::uint64_t get() const
    {
        std::lock_guard lk(mtx);
        return counter;
    }

    std::uint64_t get_exact() const
    {
        return get();
    }
};

class global_atomic_counter
{
private:
    std::atomic<std::uint64_t> counter{0};

public:
    global_atomic_counter(){}

    void update(std::size_t)
    {
        counter.fetch_add(1,std::memory_order_relaxed);
    }

    std::uint64_t get() const
    {
        return counter.load(std::memory_order_relaxed);
    }

    std::uint64_t get_exact() const
    {
        return get();
    }
};

template<std::size_t N>
class shared_counter
{
private:
    struct slot
    {
        std::uint64_t counter{0};
        mutable std::mutex mtx;
    };

    std::array<slot,N>counters;

public:
    shared_counter(){}

    void update(std::size_t threadID)
    {
        std::lock_guard lk(counters[threadID].mtx);

        counters[threadID].counter++;
    }

    std::uint64_t get() const
    {
        std::uint64_t tot{0};

        for(const auto& ctr:counters)
        {
            std::lock_guard lk(ctr.mtx);
            tot+=ctr.counter;
        }

        return tot;
    }

    std::uint64_t get_exact() const
    {
        std::array<std::unique_lock<std::mutex>,N>vlk;
        for(std::size_t i=0;i<N;i++)
        {
            vlk[i]=std::unique_lock<std::mutex>(counters[i].mtx);
        }

        std::uint64_t tot{0};
        for(const auto& ctr:counters)
        {
            tot+=ctr.counter;
        }
        return tot;
    }
};

template<std::size_t N>
class padded_shared_counter
{
private:
    struct alignas (64) slot
    {
        std::uint64_t counter{0};
        mutable std::mutex mtx;
    };

    std::array<slot,N>counters;

public:
    padded_shared_counter(){}

    void update(std::size_t threadID)
    {
        std::lock_guard lk(counters[threadID].mtx);

        counters[threadID].counter++;
    }

    std::uint64_t get() const
    {
        std::uint64_t tot{0};

        for(const auto& ctr:counters)
        {
            std::lock_guard lk(ctr.mtx);
            tot+=ctr.counter;
        }

        return tot;
    }

    std::uint64_t get_exact() const
    {
        std::array<std::unique_lock<std::mutex>,N>vlk;
        for(std::size_t i=0;i<N;i++)
        {
            vlk[i]=std::unique_lock<std::mutex>(counters[i].mtx);
        }

        std::uint64_t tot{0};
        for(const auto& ctr:counters)
        {
            tot+=ctr.counter;
        }
        return tot;
    }
};

template<std::size_t N>
class approximate_counter
{
private:
    struct slot
    {
        std::uint64_t counter{0};
        mutable std::mutex mtx;
    };
  
 	std::uint64_t       global_{0};
	mutable std::mutex  glock_;   
    std::array<slot,N>  local_;
	std::uint64_t       threshold_;
	
public:
	approximate_counter(std::uint64_t threshold)
		:threshold_(threshold)
	{}
	
	void update(std::size_t threadID)
	{
		std::lock_guard llk(local_[threadID].mtx);
		
		if(++local_[threadID].counter>=threshold_)
		{
			{
				std::lock_guard glk(glock_);
				global_+=local_[threadID].counter;
			}
			
			local_[threadID].counter=0;
		}
	}
	
	std::uint64_t get() const
	{
		std::lock_guard glk(glock_);
		return global_;
	}

    std::uint64_t get_exact() const
    {
        std::array<std::unique_lock<std::mutex>,N>vlk;
        for(std::size_t i=0;i<N;i++)
        {
            vlk[i]=std::unique_lock<std::mutex>(local_[i].mtx);
        }
        std::unique_lock glk(glock_);

        std::uint64_t tot=global_;
        for(const auto& ctr:local_)
        {
            tot+=ctr.counter;
        }
        return tot;
    }
};

template<std::size_t N>
class padded_approximate_counter
{
private:
    struct alignas (64) slot
    {
        std::uint64_t counter{0};
        mutable std::mutex mtx;
    };
  
 	std::uint64_t       global_{0};
	mutable std::mutex  glock_;   
    std::array<slot,N>  local_;
	std::uint64_t       threshold_;
	
public:
	padded_approximate_counter(std::uint64_t threshold)
		:threshold_(threshold)
	{}
	
	void update(std::size_t threadID)
	{
		std::lock_guard llk(local_[threadID].mtx);
		
		if(++local_[threadID].counter>=threshold_)
		{
			{
				std::lock_guard glk(glock_);
				global_+=local_[threadID].counter;
			}
			
			local_[threadID].counter=0;
		}
	}
	
	std::uint64_t get() const
	{
		std::lock_guard glk(glock_);
		return global_;
	}

    std::uint64_t get_exact() const
    {
        std::array<std::unique_lock<std::mutex>,N>vlk;
        for(std::size_t i=0;i<N;i++)
        {
            vlk[i]=std::unique_lock<std::mutex>(local_[i].mtx);
        }

        std::unique_lock glk(glock_);

        std::uint64_t tot=global_;
        for(const auto& ctr:local_)
        {
            tot+=ctr.counter;
        }
        return tot;
    }
};