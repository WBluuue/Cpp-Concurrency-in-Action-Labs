#pragma once

#include<queue>
#include<mutex>
#include<semaphore>
#include<optional>
#include<cstddef>
#include<utility>

template<typename T>
class SemaphoreBlockingQueue
{
private:
    const std::size_t capacity_;
    std::queue<T>queue_;

    mutable std::mutex mtx;
    std::counting_semaphore<> slots_;
    std::counting_semaphore<> items_;

public:
    explicit SemaphoreBlockingQueue(std::size_t capacity)
        :capacity_(capacity),slots_(capacity_),items_(0)
    {}

    SemaphoreBlockingQueue(const SemaphoreBlockingQueue&)=delete;
    SemaphoreBlockingQueue& operator=(const SemaphoreBlockingQueue&)=delete;

    template<typename U>
    bool push(U&& value)
    {
        slots_.acquire();

        {
            std::lock_guard lock(mtx);

            queue_.push(std::forward<U>(value));
        } 

        items_.release();
        return true;
    }

    template<typename U>
    bool try_push(U&& value)
    {
        if(!slots_.try_acquire())
        {
            return false;
        }

        {
            std::lock_guard lock(mtx);

            queue_.push(std::forward<U>(value));
        } 

        items_.release();
        return true;
    }

    std::optional<T> wait_and_pop()
    {
        items_.acquire();

        std::optional<T> value;

        {
            std::lock_guard lock(mtx);

            value.emplace(std::move(queue_.front()));
            queue_.pop();   
        }

        slots_.release();
        return value;
    }

    std::optional<T> try_pop()
    {
        if(!items_.try_acquire())
        {
            return std::nullopt;
        }
        
        std::optional<T> value;

        {
            std::lock_guard lock(mtx);

            value.emplace(std::move(queue_.front()));
            queue_.pop();   
        }

        slots_.release();
        return value;
    }

public:
    bool empty() const noexcept 
    { 
        std::lock_guard lock(mtx);
        return queue_.empty();
    }
    
    std::size_t size() const noexcept
    { 
        std::lock_guard lock(mtx);
        return queue_.size(); 
    }
};