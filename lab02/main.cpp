#include <cstddef>
#include <exception>
#include <iostream>
#include <latch>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "bounded_blocking_queue.hpp"

namespace
{
void check(bool condition,const char* expression,int line)
{
    if(!condition)
        throw std::runtime_error(std::string(__FILE__)+":"+std::to_string(line)+
                                 " check failed: "+expression);
}

#define CHECK(condition) check(static_cast<bool>(condition),#condition,__LINE__)

void test_constructor()
{
    bool rejected_zero=false;
    try
    {
        BoundedBlockingQueue<int> queue(0);
    }
    catch(const std::invalid_argument&)
    {
        rejected_zero=true;
    }
    CHECK(rejected_zero);

    BoundedBlockingQueue<int> queue(1);
    CHECK(queue.empty());
    CHECK(queue.size()==0);
    CHECK(!queue.is_closed());
}

void test_fifo()
{
    BoundedBlockingQueue<int> queue(3);
    CHECK(queue.push(10));
    CHECK(queue.try_push(20));
    CHECK(queue.push(30));
    CHECK(queue.size()==3);
    CHECK(!queue.empty());

    CHECK(queue.try_pop()==10);
    CHECK(queue.size()==2);
    CHECK(queue.wait_and_pop()==20);
    CHECK(queue.size()==1);
    CHECK(!queue.empty());
    CHECK(queue.try_pop()==30);
    CHECK(queue.size()==0);
    CHECK(queue.empty());
}

void test_capacity()
{
    BoundedBlockingQueue<int> queue(2);
    CHECK(queue.try_push(1));
    CHECK(queue.try_push(2));
    CHECK(!queue.try_push(3));
    CHECK(queue.size()==2);

    CHECK(queue.try_pop()==1);
    CHECK(queue.try_push(4));
    CHECK(queue.try_pop()==2);
    CHECK(queue.try_pop()==4);
    CHECK(!queue.is_closed());
    CHECK(!queue.try_pop());
}

void test_forwarding()
{
    BoundedBlockingQueue<std::string> queue(6);
    std::string lvalue="mutable lvalue";
    const std::string const_lvalue="const lvalue";

    CHECK(queue.push(lvalue));
    CHECK(queue.push(const_lvalue));
    CHECK(queue.push(std::string("rvalue")));
    CHECK(queue.try_push(lvalue));
    CHECK(queue.try_push(const_lvalue));
    CHECK(queue.try_push(std::string("rvalue")));
    CHECK(lvalue=="mutable lvalue");

    for(int i=0;i<2;++i)
    {
        CHECK(queue.try_pop()=="mutable lvalue");
        CHECK(queue.try_pop()=="const lvalue");
        CHECK(queue.try_pop()=="rvalue");
    }
}

void test_move_only()
{
    BoundedBlockingQueue<std::unique_ptr<int>> queue(2);
    auto first=std::make_unique<int>(10);
    auto second=std::make_unique<int>(20);
    auto pending=std::make_unique<int>(30);
    const int* original=pending.get();

    CHECK(queue.push(std::move(first)));
    CHECK(!first);
    CHECK(queue.try_push(std::move(second)));
    CHECK(!second);
    CHECK(!queue.try_push(std::move(pending)));
    CHECK(pending.get()==original);

    const auto first_out=queue.wait_and_pop();
    CHECK(first_out && *first_out && **first_out==10);
    const auto second_out=queue.try_pop();
    CHECK(second_out && *second_out && **second_out==20);

    queue.close();
    CHECK(!queue.push(std::move(pending)));
    CHECK(pending.get()==original);
    CHECK(!queue.try_push(std::move(pending)));
    CHECK(pending.get()==original);
}

void test_close()
{
    BoundedBlockingQueue<int> queue(3);
    CHECK(queue.push(10));
    CHECK(queue.push(20));

    queue.close();
    CHECK(queue.is_closed());
    CHECK(!queue.push(30));
    CHECK(!queue.try_push(40));
    queue.close();
    CHECK(queue.size()==2);
    CHECK(queue.wait_and_pop()==10);
    CHECK(queue.try_pop()==20);

    queue.close();
    CHECK(queue.is_closed());
    CHECK(queue.empty());
    CHECK(!queue.wait_and_pop());
    CHECK(!queue.try_pop());
}

void test_spsc(std::size_t capacity)
{
    constexpr int count=100'000;
    BoundedBlockingQueue<int> queue(capacity);
    int produced=0;
    std::vector<int> consumed;
    consumed.reserve(count);

    std::jthread consumer([&]
    {
        while(auto value=queue.wait_and_pop())
            consumed.push_back(*value);
    });
    std::jthread producer([&]
    {
        for(;produced<count;++produced)
        {
            if(!queue.push(produced))
                return;
        }
    });

    producer.join();
    queue.close();
    consumer.join();

    CHECK(produced==count);
    CHECK(consumed.size()==static_cast<std::size_t>(produced));
    for(int i=0;i<count;++i)
    {
        if(consumed[i]!=i)
            throw std::runtime_error("FIFO mismatch at index "+std::to_string(i)+
                                     ", got "+std::to_string(consumed[i]));
    }
    CHECK(queue.empty());
    CHECK(queue.size()==0);
    CHECK(queue.is_closed());
}

void test_push_when_full()
{
    BoundedBlockingQueue<int> queue(1);
    CHECK(queue.push(10));

    // Signal immediately before the queue call.
    std::latch ready(1);
    bool pushed=false;
    std::jthread producer([&]
    {
        ready.count_down();
        pushed=queue.push(20);
    });

    ready.wait();
    const auto size_before_pop=queue.size();
    const auto first=queue.try_pop();
    if(!first)
        queue.close();
    producer.join();

    CHECK(size_before_pop==1);
    CHECK(first==10);
    CHECK(pushed);
    CHECK(queue.try_pop()==20);
    CHECK(queue.empty());
}

void test_pop_when_empty()
{
    BoundedBlockingQueue<int> queue(1);
    CHECK(queue.empty());

    std::latch ready(1);
    std::optional<int> received;
    std::jthread consumer([&]
    {
        ready.count_down();
        received=queue.wait_and_pop();
    });

    ready.wait();
    const bool pushed=queue.push(10);
    if(!pushed)
        queue.close();
    consumer.join();

    CHECK(pushed);
    CHECK(received==10);
    CHECK(queue.empty());
}
}

int main()
{
    int passed=0;
    auto run=[&](std::string_view name,auto test)
    {
        std::cout<<name<<" ... "<<std::flush;
        test();
        std::cout<<"PASS\n";
        ++passed;
    };

    try
    {
        run("Constructor",test_constructor);
        run("FIFO",test_fifo);
        run("Capacity",test_capacity);
        run("Perfect forwarding",test_forwarding);
        run("Move-only ownership",test_move_only);
        run("Close protocol",test_close);

        constexpr std::size_t capacities[]{1,16,256,4096};
        for(auto capacity:capacities)
        {
            run("SPSC capacity="+std::to_string(capacity),[capacity]
            {
                test_spsc(capacity);
            });
        }
        run("Push on full queue",test_push_when_full);
        run("Pop on empty queue",test_pop_when_empty);
    }
    catch(const std::exception& error)
    {
        std::cout<<"FAIL\n"<<error.what()<<'\n';
        return 1;
    }

    std::cout<<passed<<" tests passed\n";
}
