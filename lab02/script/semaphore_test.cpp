#include <cstddef>
#include <exception>
#include <iostream>
#include <latch>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "queue_test_checks.hpp"
#include "semaphore_blocking_queue.hpp"

namespace
{
template<typename Try>
auto retry_available(Try attempt)
{
    // A bounded check for try_acquire's permitted spurious failures.
    auto result=attempt();
    for(int tries=1;!result&&tries<64;++tries)
        result=attempt();
    return result;
}

void test_initial_state()
{
    SemaphoreBlockingQueue<int> queue(1);
    CHECK(queue.empty());
    CHECK(queue.size()==0);
    CHECK(!queue.try_pop());
}

void test_fifo()
{
    SemaphoreBlockingQueue<int> queue(3);
    CHECK(queue.push(10));
    CHECK(queue.push(20));
    CHECK(queue.push(30));
    CHECK(queue.size()==3);
    CHECK(queue.wait_and_pop()==10);
    CHECK(retry_available([&]{ return queue.try_pop(); })==20);
    CHECK(queue.size()==1);
    CHECK(queue.wait_and_pop()==30);
    CHECK(queue.empty());
}

void test_capacity()
{
    SemaphoreBlockingQueue<int> queue(2);
    CHECK(queue.push(1));
    CHECK(queue.push(2));
    CHECK(!queue.try_push(3));
    CHECK(queue.size()==2);
    CHECK(queue.wait_and_pop()==1);
    CHECK(retry_available([&]{ return queue.try_push(4); }));
    CHECK(queue.wait_and_pop()==2);
    CHECK(queue.wait_and_pop()==4);
    CHECK(!queue.try_pop());
}

void test_forwarding()
{
    SemaphoreBlockingQueue<std::string> queue(6);
    std::string lvalue="mutable lvalue";
    const std::string const_lvalue="const lvalue";
    auto try_push=[&](auto&& value)
    {
        return retry_available([&]{ return queue.try_push(std::forward<decltype(value)>(value)); });
    };
    CHECK(queue.push(lvalue));
    CHECK(queue.push(const_lvalue));
    CHECK(queue.push(std::string("rvalue")));
    CHECK(try_push(lvalue));
    CHECK(try_push(const_lvalue));
    CHECK(try_push(std::string("rvalue")));
    CHECK(lvalue=="mutable lvalue");
    for(int i=0;i<2;++i)
    {
        CHECK(queue.wait_and_pop()=="mutable lvalue");
        CHECK(queue.wait_and_pop()=="const lvalue");
        CHECK(queue.wait_and_pop()=="rvalue");
    }
}

void test_move_only()
{
    SemaphoreBlockingQueue<std::unique_ptr<int>> queue(1);
    auto first=std::make_unique<int>(10);
    auto pending=std::make_unique<int>(20);
    const auto* original=pending.get();
    CHECK(queue.push(std::move(first)));
    CHECK(!first);
    CHECK(!queue.try_push(std::move(pending)));
    CHECK(pending.get()==original);

    auto popped=retry_available([&]{ return queue.try_pop(); });
    CHECK(popped&&*popped&&**popped==10);
    CHECK(retry_available([&]
    {
        const bool pushed=queue.try_push(std::move(pending));
        if(!pushed)
            CHECK(pending.get()==original);
        return pushed;
    }));
    CHECK(!pending);
    popped=queue.wait_and_pop();
    CHECK(popped&&popped->get()==original&&**popped==20);
    CHECK(queue.empty());
}

void test_push_when_full()
{
    SemaphoreBlockingQueue<int> queue(1);
    CHECK(queue.push(10));
    std::latch ready(1);
    bool pushed=false;
    std::jthread producer([&]
    {
        ready.count_down();
        pushed=queue.push(20);
    });
    ready.wait();
    const auto size_before_pop=queue.size();
    const auto first=queue.wait_and_pop();
    producer.join();

    CHECK(size_before_pop==1);
    CHECK(first==10);
    CHECK(pushed);
    CHECK(queue.wait_and_pop()==20);
    CHECK(queue.empty());
}

void test_pop_when_empty()
{
    SemaphoreBlockingQueue<int> queue(1);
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
    consumer.join();

    CHECK(pushed);
    CHECK(received==10);
    CHECK(queue.empty());
}

void test_concurrent(std::size_t producer_count,std::size_t consumer_count,
                     std::size_t capacity,std::size_t count)
{
    const auto total=producer_count*count;
    CHECK(total%consumer_count==0);
    const auto per_consumer=total/consumer_count;
    SemaphoreBlockingQueue<std::size_t> queue(capacity);
    std::latch start(static_cast<std::ptrdiff_t>(producer_count+consumer_count));
    std::vector<std::size_t> produced(producer_count);
    std::vector<std::vector<std::size_t>> consumed(consumer_count);
    std::vector<std::jthread> producers(producer_count);
    std::vector<std::jthread> consumers(consumer_count);

    for(std::size_t id=0;id<consumers.size();++id)
    {
        consumers[id]=std::jthread([&,id]
        {
            auto& values=consumed[id];
            values.reserve(per_consumer);
            start.arrive_and_wait();
            for(std::size_t i=0;i<per_consumer;++i)
            {
                const auto value=queue.wait_and_pop();
                if(!value)
                    break;
                values.push_back(*value);
            }
        });
    }
    for(std::size_t id=0;id<producers.size();++id)
    {
        producers[id]=std::jthread([&,id]
        {
            const auto first=id*count;
            start.arrive_and_wait();
            std::size_t pushed=0;
            for(;pushed<count;++pushed)
            {
                if(!queue.push(first+pushed))
                    break;
            }
            produced[id]=pushed;
        });
    }

    for(auto& producer:producers)
        producer.join();
    for(auto& consumer:consumers)
        consumer.join();

    queue_tests::verify_transfers(produced,consumed,count);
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
        run("Initial state",test_initial_state);
        run("FIFO",test_fifo);
        run("Capacity",test_capacity);
        run("Perfect forwarding",test_forwarding);
        run("Move-only ownership",test_move_only);
        run("Push on full queue",test_push_when_full);
        run("Pop on empty queue",test_pop_when_empty);
        run("SPSC 1P1C capacity=1",[]{ test_concurrent(1,1,1,10'000); });
        run("MPSC 4P1C capacity=16",[]{ test_concurrent(4,1,16,10'000); });
        run("SPMC 1P4C capacity=16",[]{ test_concurrent(1,4,16,10'000); });
        run("MPMC 2P2C capacity=256",[]{ test_concurrent(2,2,256,10'000); });
        run("MPMC stress 4P4C capacity=1",[]{ test_concurrent(4,4,1,100'000); });
    }
    catch(const std::exception& error)
    {
        std::cout<<"FAIL\n"<<error.what()<<'\n';
        return 1;
    }
    std::cout<<passed<<" tests passed\n";
}
