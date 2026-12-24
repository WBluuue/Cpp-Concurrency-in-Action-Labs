#pragma once

#include<mutex>
#include<optional>
#include<memory>
#include<utility>

template<typename T>
class SingleLockQueue
{
private:
    struct Node
    {
        std::optional<T> data_;
        Node* next_{nullptr};
    };

    Node* head_;
    Node* tail_;
    std::mutex mtx_;

public:
    SingleLockQueue()
        :head_(new Node),tail_(head_)
    {}
    
    ~SingleLockQueue()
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
        auto new_node=std::make_unique<Node>(std::move(value));

        std::lock_guard lk(mtx_);

        tail_->next_=new_node.get();
        tail_=new_node.release();
    }

    std::optional<T>try_pop()
    {
        Node* old_head;
        std::optional<T> res;

        {
            std::lock_guard lk(mtx_);

            if(head_==tail_)
            {
                return std::nullopt;
            }

            old_head=head_;
            
            res.emplace(std::move( *(head_->next_->data_) ));
            head_->next_->data_.reset();
            
            head_=head_->next_;
        }

        delete old_head;
        return res;
    }
};