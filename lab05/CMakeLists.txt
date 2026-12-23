cmake_minimum_required(VERSION 3.20)

project(lab05 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Threads REQUIRED)

enable_testing()

add_executable(stack_test stack/stack_test.cpp)
add_executable(retired_stack_test stack/stack_test.cpp)
target_compile_definitions(retired_stack_test PRIVATE LAB05_TEST_RETIRED)
add_executable(reclamation_test stack/reclamation_test.cpp)

foreach(target stack_test retired_stack_test reclamation_test)
    target_include_directories(${target} PRIVATE common stack)
    target_link_libraries(${target} PRIVATE Threads::Threads)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
endforeach()

function(register_case target name label)
    add_test(NAME ${name} COMMAND ${target} ${name})
    set_tests_properties(${name} PROPERTIES TIMEOUT 90 LABELS ${label})
endfunction()

foreach(stack mutex treiber retired)
    if(stack STREQUAL "retired")
        set(target retired_stack_test)
    else()
        set(target stack_test)
    endif()
    foreach(test basic repeat move_only lifetime)
        register_case(${target} ${stack}.${test} stack)
    endforeach()
    register_case(${target} ${stack}.parallel_push concurrency)
    if(NOT stack STREQUAL "treiber")
        register_case(${target} ${stack}.parallel_pop concurrency)
        register_case(${target} ${stack}.mpmc concurrency)
    endif()
endforeach()

register_case(retired_stack_test retired.stress concurrency)
register_case(retired_stack_test retired.exhaustion stack)
register_case(retired_stack_test retired.isolation stack)

foreach(test exclusive slots owner_reuse exhaustion)
    register_case(reclamation_test hp.${test} hazard)
endforeach()
foreach(test unprotected protected threshold compact shared_protection paused_protection
             exit_buffer reuse_buffer isolation destroy_all full_hazards)
    register_case(reclamation_test list.${test} retirement)
endforeach()
