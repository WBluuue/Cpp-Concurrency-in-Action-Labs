#pragma once

#include<optional>
#include<atomic>
#include<utility>

template<typename T>
class MichaelScottQueue
{
private:
    struct Node
    {
        std::optional<T> data_;
        std::atomic<Node*> next_{nullptr};
    };

    std::atomic<Node*> head_;
    std::atomic<Node*> tail_;

public:
    MichaelScottQueue()
        :head_(new Node),tail_(head_.load())
    {}

    ~MichaelScottQueue()
    {
        Node* cur=head_;
        while(cur)
        {
            Node* next=cur->next_;
            delete cur;
            cur=next;
        }
    }

public:
    void push(T value)
    {
        Node* new_node=new Node(std::move(value)); 

        while(true)
        {
            // Observe first
            Node* old_tail=tail_.load(std::memory_order_acquire);
            Node* next=old_tail->next_.load(std::memory_order_acquire);

            // Verify status of tail_
            if(old_tail!=tail_.load(std::memory_order_relaxed))
            {
                continue;
            }

            // About to push
            if(next==nullptr)
            {
                // Access permission to push data
                if(old_tail->next_.compare_exchange_strong(next,new_node,
                    std::memory_order_release,std::memory_order_relaxed))
                {
                    // Try to update tail_
                    tail_.compare_exchange_strong(old_tail,new_node,
                        std::memory_order_release,std::memory_order_relaxed);
                    return ;
                }
            }
            // Someone has pushed data -> Try to help change tail_ 
            else
            {
                tail_.compare_exchange_strong(old_tail,next,
                    std::memory_order_release,std::memory_order_relaxed);
            }
        }
    }

    std::optional<T> try_pop()
    {
        while(true)
        {
            //Observe first
            Node* old_head=head_.load(std::memory_order_acquire);
            Node* old_tail=tail_.load(std::memory_order_acquire);
            Node* next=old_head->next_.load(std::memory_order_acquire);

            if(old_head!=head_.load(std::memory_order_relaxed))
            {
                continue;
            }

            if(old_head==old_tail)
            {
                if(next==nullptr)
                {
                    return std::nullopt;
                }

                // Someone has pushed data -> Try to help change tail_
                tail_.compare_exchange_strong(old_tail,next,
                    std::memory_order_release,std::memory_order_relaxed);
            }
            else
            {
                // Try to change head_
                if(head_.compare_exchange_strong(old_head,next,
                    std::memory_order_release,std::memory_order_relaxed))
                {
                    auto res=std::make_optional(std::move(*next->data_));

                    next->data_.reset();

                    delete old_head;

                    return res;
                }
            }
        }
    }
};