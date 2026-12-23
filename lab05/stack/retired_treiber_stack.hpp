#pragma once

#include"retired_list.hpp"

#include<atomic>
#include<optional>
#include<utility>

template<typename T>
class RetiredTreiberStack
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

    std::atomic<Node*>head_{nullptr};
    RetiredList<Node>retired_;

public:
    RetiredTreiberStack(){}

    ~RetiredTreiberStack()
    {
        Node* cur=head_.load();
        while(cur)
        {
            Node* next=cur->next_;
            delete cur;
            cur=next;
        }
    }

    void push(T value)
    {
        auto new_node=new Node(std::move(value));

        new_node->next_=head_.load();
        while(!head_.compare_exchange_weak(new_node->next_,new_node));
    }

    std::optional<T> try_pop()
    {
        Node* old_head;
        std::optional<T>res;

        {
            HazardGuard guard;

            while(true)
            {
                old_head=guard.protect(head_);
                if(!old_head)
                {
                    return std::nullopt;
                }

                if(head_.compare_exchange_strong(old_head,old_head->next_))
                {
                    res.emplace(std::move(old_head->data_));
                    break;
                }
            }
        }

        retired_.retire(old_head);
        return res;
    }
};