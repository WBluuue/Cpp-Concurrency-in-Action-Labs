#pragma once

#include<queue>
#include<mutex>
#include<condition_variable>
#include<optional>
#include<cstddef>
#include<stdexcept>
#include<utility>
#include<type_traits>

template<typename T>
class BoundedBlockingQueue
{
private:
    const std::size_t capacity_;
    std::queue<T>queue_;

    mutable std::mutex mutex_;
    std::condition_variable popable_;
    std::condition_variable addable_;

    bool close_{false};

public:
    explicit BoundedBlockingQueue(std::size_t capacity)
        :capacity_(capacity)
    {
        if(capacity_==0)
        {
            throw std::invalid_argument("capacity must be greater than 0");
        }
    }

    BoundedBlockingQueue(const BoundedBlockingQueue&)=delete;
    BoundedBlockingQueue& operator=(const BoundedBlockingQueue&)=delete;

    template<typename U>
    bool push(U&& value)
    {
        std::unique_lock lock(mutex_);

        addable_.wait(lock,[this]()
        {
            return close_ || queue_.size()<capacity_;
        });

        if(close_)
        {
            return false;
        }

        queue_.push(std::forward<U>(value));
        popable_.notify_one();
        return true;
    }

    template<typename U>
    bool try_push(U&& value)
    {
        std::lock_guard lock(mutex_);

        if(close_ || queue_.size()>=capacity_)
        {
            return false;
        }

        queue_.push(std::forward<U>(value));
        popable_.notify_one();
        return true;
    }

    std::optional<T> wait_and_pop()
    {
        std::unique_lock lock(mutex_);

        popable_.wait(lock,[this]()
        {
            return close_ || !queue_.empty();
        });

        if(queue_.empty())
        {
            // queue is closed
            return std::nullopt;
        }

        auto value=std::make_optional(std::move(queue_.front()));
        queue_.pop();
        addable_.notify_one();
        return value;
    }

    std::optional<T> try_pop()
    {
        std::lock_guard lock(mutex_);

        if(queue_.empty())
        {
            // queue is closed
            return std::nullopt;
        }

        auto value=std::make_optional(std::move(queue_.front()));
        queue_.pop();
        addable_.notify_one();
        return value;
    }

    void close() noexcept
    {
        std::lock_guard lock(mutex_);

        close_=true;

        addable_.notify_all();
        popable_.notify_all();
    }

public:    
    bool empty() const noexcept
    {
        std::lock_guard lock(mutex_);
        return queue_.empty();
    }

    std::size_t size() const noexcept
    {
        std::lock_guard lock(mutex_);
        return queue_.size();
    }

    bool is_closed() const noexcept
    {
        std::lock_guard lock(mutex_);
        return close_;
    }
};