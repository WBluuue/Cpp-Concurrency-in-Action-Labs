#pragma once

#include<atomic>
#include<memory>
#include<utility>
#include<optional>

template<typename T>
class TreiberStack
{
private:
    struct Node
    {
        T data_;
        Node* next_{nullptr};

        Node(T&& data)
            :data_(std::move(data))
        {}
    };

    std::atomic<Node*> head_{nullptr};

public:
    TreiberStack(){}

    ~TreiberStack()
    {
        Node* cur=head_.load(std::memory_order_relaxed);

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
        auto new_node=new Node(std::move(value));
        
        new_node->next_=head_.load(std::memory_order_relaxed);
        while(!head_.compare_exchange_weak(new_node->next_,new_node,
            std::memory_order_release,std::memory_order_relaxed));
    }

    std::optional<T> try_pop()
    {
        auto old_head=head_.load(std::memory_order_acquire);
        while(old_head && 
            !head_.compare_exchange_weak(old_head,old_head->next_,
            std::memory_order_acquire,std::memory_order_acquire));

        if(old_head==nullptr)
        {
            return std::nullopt;
        }

        std::unique_ptr<Node>node(old_head);
        return std::make_optional(std::move(old_head->data_));
    }
};