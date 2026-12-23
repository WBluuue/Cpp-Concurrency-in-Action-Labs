#pragma once

#include"retired_list.hpp"

#include<optional>
#include<atomic>
#include<utility>

template<typename T>
class HazardQueue
{
private:
    struct Node
    {
        std::optional<T> data_;
        std::atomic<Node*> next_{nullptr};
    };

    std::atomic<Node*> head_;
    std::atomic<Node*> tail_;

    RetiredList<Node>retired_;

public:
    HazardQueue()
        :head_(new Node),tail_(head_.load())
    {}

    ~HazardQueue()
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
        HazardGuard tail_guard(0);
        HazardGuard next_guard(1);
    
        Node* new_node=new Node(std::move(value)); 

        while(true)
        {
            // Observe first
            Node* old_tail=tail_guard.protect(tail_);
            Node* next=old_tail->next_.load();
            next_guard.publish(next?next:new_node);

            // Verify status of tail_
            if(old_tail!=tail_.load())
            {
                continue;
            }

            // About to push
            if(next==nullptr)
            {
                // Access permission to push data
                if(old_tail->next_.compare_exchange_strong(next,new_node))
                {
                    // Try to update tail_
                    tail_.compare_exchange_strong(old_tail,new_node);
                    return ;
                }
            }
            // Someone has pushed data -> Try to help change tail_ 
            else
            {
                tail_.compare_exchange_strong(old_tail,next);
            }
        }
    }

    std::optional<T> try_pop()
    {
        Node* old_head;
        std::optional<T>res;

        {
            HazardGuard head_guard(0);
            HazardGuard next_guard(1);

            while(true)
            {
                //Observe first
                old_head=head_guard.protect(head_);
                Node* old_tail=tail_.load();
                Node* next=old_head->next_.load();
                next_guard.publish(next);

                if(old_head!=head_.load())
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
                    tail_.compare_exchange_strong(old_tail,next);
                }
                else
                {
                    // Try to change head_
                    if(head_.compare_exchange_strong(old_head,next))
                    {
                        res.emplace(std::move(*next->data_));

                        next->data_.reset();

                        break;
                    }
                }
            }
        }

        retired_.retire(old_head);
        return res;
    }
};