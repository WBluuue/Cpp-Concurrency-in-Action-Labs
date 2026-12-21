cmake_minimum_required(VERSION 3.20)
project(lab04 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Threads REQUIRED)

add_executable(counter_test counter_test.cpp)
target_link_libraries(counter_test PRIVATE Threads::Threads)
target_compile_options(counter_test PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()
add_test(NAME counter_test COMMAND counter_test)
set_tests_properties(counter_test PROPERTIES TIMEOUT 60)

add_executable(counter_bench benchmark.cpp)
target_link_libraries(counter_bench PRIVATE Threads::Threads)
target_compile_options(counter_bench PRIVATE -Wall -Wextra -Wpedantic)
