#pragma once

#include<mutex>
#include<optional>
#include<atomic>
#include<memory>
#include<utility>

template<typename T>
class TwoLockQueue
{
private:
	struct Node
	{
		std::optional<T>data_;
		std::atomic<Node*>next_{nullptr};
	};
	
    Node* head_;
    Node* tail_;

    std::mutex head_mtx_;
    std::mutex tail_mtx_;
	
public:
	TwoLockQueue()
		:head_(new Node),tail_(head_)
	{}

    ~TwoLockQueue()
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

        std::lock_guard tail_lock(tail_mtx_);

        tail_->next_.store(new_node.get(),std::memory_order_release);
        tail_=new_node.release();
	}

	std::optional<T>try_pop()
	{
        Node* old_head;
        std::optional<T>res;
         
        {
            std::lock_guard head_lock(head_mtx_);

            auto* next=head_->next_.load(std::memory_order_acquire);
            if(next==nullptr)
            {
                return std::nullopt;
            }

            old_head=head_;

            res.emplace(std::move( *(next->data_) ));
            next->data_.reset();

            head_=next;
        }

        delete old_head;
        return res;
	}
};