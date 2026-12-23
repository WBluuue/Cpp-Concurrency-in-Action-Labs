#pragma once

#include<mutex>
#include<optional>
#include<memory>
#include<utility>

template<typename T>
class MutexStack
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

    Node* head_{nullptr};
    std::mutex mtx_;

public:
    MutexStack(){}

    ~MutexStack()
    {
        Node* next;
        while(head_)
        {
            next=head_->next_;
            
            delete head_;

            head_=next;
        }
    }

public:
    void push(T value)
    {
        auto new_node=std::make_unique<Node>(std::move(value));

        std::lock_guard lk(mtx_);

        new_node->next_=head_;
        head_=new_node.release();
    }

    std::optional<T> try_pop()
    {
        std::unique_ptr<Node>old_head;

        {
            std::lock_guard lk(mtx_);

            if(head_==nullptr)
            {
                return std::nullopt;
            }

            old_head.reset(head_);
            head_=head_->next_;
        }

        return std::make_optional(std::move(old_head->data_));
    }    
};