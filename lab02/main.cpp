#include <algorithm>
#include <array>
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

constexpr std::size_t close_worker_count=4;

template<typename Work>
auto start_close_workers(Work work)
{
    std::array<std::jthread,close_worker_count> workers;
    for(std::size_t i=0;i<workers.size();++i)
        workers[i]=std::jthread(work,i);
    return workers;
}

void test_close_empty()
{
    BoundedBlockingQueue<int> queue(1);
    std::latch ready(close_worker_count);
    std::array<bool,close_worker_count> returned_empty{};
    auto consumers=start_close_workers([&](std::size_t i)
    {
        ready.count_down();
        returned_empty[i]=!queue.wait_and_pop();
    });

    ready.wait();
    queue.close();
    for(auto& consumer:consumers)
        consumer.join();

    for(bool empty:returned_empty)
        CHECK(empty);
    CHECK(queue.is_closed());
    CHECK(queue.empty());
}

void test_close_full()
{
    BoundedBlockingQueue<int> queue(1);
    CHECK(queue.push(10));

    std::latch ready(close_worker_count);
    std::array<bool,close_worker_count> rejected{};
    auto producers=start_close_workers([&](std::size_t i)
    {
        ready.count_down();
        rejected[i]=!queue.push(20);
    });

    ready.wait();
    queue.close();
    for(auto& producer:producers)
        producer.join();

    for(bool failed:rejected)
        CHECK(failed);
    CHECK(queue.is_closed());
    CHECK(queue.size()==1);
    CHECK(queue.try_pop()==10);
    CHECK(queue.empty());
}

void test_close_draining()
{
    constexpr int count=32;
    BoundedBlockingQueue<int> queue(count);
    for(int value=0;value<count;++value)
        CHECK(queue.push(value));
    queue.close();

    std::latch start(close_worker_count);
    std::array<std::vector<int>,close_worker_count> received;
    auto consumers=start_close_workers([&](std::size_t i)
    {
        start.arrive_and_wait();
        while(auto value=queue.wait_and_pop())
            received[i].push_back(*value);
    });
    for(auto& consumer:consumers)
        consumer.join();

    std::array<int,count> occurrences{};
    for(const auto& values:received)
    {
        for(int value:values)
        {
            CHECK(value>=0 && value<count);
            ++occurrences[value];
        }
    }
    for(int occurrence:occurrences)
        CHECK(occurrence==1);
    CHECK(queue.is_closed());
    CHECK(queue.empty());
}

void test_concurrent_close()
{
    BoundedBlockingQueue<int> queue(3);
    CHECK(queue.push(10));
    CHECK(queue.push(20));

    std::latch start(close_worker_count);
    std::array<bool,close_worker_count> closed{};
    auto workers=start_close_workers([&](std::size_t i)
    {
        start.arrive_and_wait();
        queue.close();
        closed[i]=queue.is_closed();
    });
    for(auto& worker:workers)
        worker.join();

    for(bool observed_closed:closed)
        CHECK(observed_closed);
    CHECK(queue.is_closed());
    CHECK(!queue.push(30));
    CHECK(!queue.try_push(40));
    CHECK(queue.size()==2);
    CHECK(queue.try_pop()==10);
    CHECK(queue.try_pop()==20);
    CHECK(queue.empty());
}

void test_ownership_on_close()
{
    BoundedBlockingQueue<std::unique_ptr<int>> queue(1);
    CHECK(queue.push(std::make_unique<int>(10)));
    auto pending=std::make_unique<int>(20);
    const int* original=pending.get();

    std::latch ready(1);
    bool rejected=false;
    std::jthread producer([&]
    {
        ready.count_down();
        rejected=!queue.push(std::move(pending));
    });

    ready.wait();
    queue.close();
    producer.join();

    CHECK(rejected);
    CHECK(pending.get()==original);
    CHECK(*pending==20);
}

void test_concurrent(std::size_t producer_count,std::size_t consumer_count,
                     std::size_t capacity,std::size_t count)
{
    const auto total=producer_count*count;
    BoundedBlockingQueue<std::size_t> queue(capacity);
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
            start.arrive_and_wait();
            while(auto value=queue.wait_and_pop())
                values.push_back(*value);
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
    queue.close();
    for(auto& consumer:consumers)
        consumer.join();

    for(std::size_t id=0;id<produced.size();++id)
    {
        if(produced[id]!=count)
            throw std::runtime_error("Producer "+std::to_string(id)+
                                     " could not enqueue value "+std::to_string(id*count+produced[id]));
    }

    std::vector<unsigned char> seen(total);
    std::size_t consumed_count=0;
    for(std::size_t id=0;id<consumed.size();++id)
    {
        for(auto value:consumed[id])
        {
            if(value>=total)
                throw std::runtime_error("Consumer "+std::to_string(id)+
                                         " returned out-of-range value "+std::to_string(value));
            if(seen[value])
                throw std::runtime_error("Duplicate value "+std::to_string(value)+
                                         " in consumer "+std::to_string(id)+" results");
            seen[value]=1;
            ++consumed_count;
        }
    }
    if(consumed_count!=total)
    {
        const auto missing=std::find(seen.cbegin(),seen.cend(),0)-seen.cbegin();
        throw std::runtime_error("Consumed "+std::to_string(consumed_count)+
                                 " of "+std::to_string(total)+" values, first missing value "+
                                 std::to_string(missing));
    }

    // With one consumer, its result order is the dequeue order.
    if(consumer_count==1)
    {
        std::vector<std::size_t> next_offset(producer_count);
        for(auto value:consumed.front())
        {
            const auto id=value/count;
            const auto expected=id*count+next_offset[id];
            if(value!=expected)
                throw std::runtime_error("Producer "+std::to_string(id)+
                                         " FIFO mismatch, expected "+std::to_string(expected)+
                                         ", got "+std::to_string(value));
            ++next_offset[id];
        }
    }
    CHECK(queue.empty());
    CHECK(queue.is_closed());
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
    auto run_concurrent=[&](std::string_view name,std::size_t producers,std::size_t consumers,
                            std::size_t capacity,std::size_t count)
    {
        run(std::string(name)+" "+std::to_string(producers)+"P"+std::to_string(consumers)+
            "C capacity="+std::to_string(capacity)+" items/producer="+std::to_string(count)+
            " values=[0,"+std::to_string(producers*count)+")",[&]
        {
            test_concurrent(producers,consumers,capacity,count);
        });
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
        run("Close Empty",test_close_empty);
        run("Close Full",test_close_full);
        run("Close Draining",test_close_draining);
        run("Concurrent Close",test_concurrent_close);
        run("Ownership on Close",test_ownership_on_close);

        struct ThreadCounts
        {
            std::string_view name;
            std::size_t producers;
            std::size_t consumers;
        };
        constexpr ThreadCounts combinations[]
        {
            {"MPSC",4,1},
            {"SPMC",1,4},
            {"MPMC",2,2},
            {"MPMC",4,4},
            {"MPMC",8,8}
        };
        for(auto [name,producers,consumers]:combinations)
        {
            for(auto capacity:capacities)
                run_concurrent(name,producers,consumers,capacity,10'000);
        }

        run_concurrent("MPMC stress",4,4,1,100'000);
        run_concurrent("MPMC stress",8,8,256,100'000);
    }
    catch(const std::exception& error)
    {
        std::cout<<"FAIL\n"<<error.what()<<'\n';
        return 1;
    }

    std::cout<<passed<<" tests passed\n";
}
