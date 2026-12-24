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

add_executable(linked_queue_test linked_queue/queue_test.cpp)
target_include_directories(linked_queue_test PRIVATE common stack linked_queue)
target_link_libraries(linked_queue_test PRIVATE Threads::Threads)
target_compile_options(linked_queue_test PRIVATE -Wall -Wextra -Wpedantic -Wshadow)

foreach(queue single_queue two_queue ms_queue hazard_queue)
    foreach(test basic refill move_only lifetime push_exception pop_exception)
        register_case(linked_queue_test ${queue}.${test} linked_queue)
    endforeach()
    register_case(linked_queue_test ${queue}.parallel_push queue_concurrency)
    if(NOT queue STREQUAL "ms_queue")
        foreach(test spsc mpsc spmc mpmc linearization stress)
            register_case(linked_queue_test ${queue}.${test} queue_concurrency)
        endforeach()
    endif()
endforeach()
register_case(linked_queue_test hazard_queue.instance_reuse queue_concurrency)
register_case(linked_queue_test hazard_queue.push_only queue_concurrency)

set(instrumented_header "${CMAKE_CURRENT_BINARY_DIR}/instrumented_hazard_queue.hpp")
add_custom_command(
    OUTPUT "${instrumented_header}"
    COMMAND ${CMAKE_COMMAND}
        "-DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/linked_queue/hazard_queue.hpp"
        "-DOUTPUT=${instrumented_header}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/linked_queue/instrument_hazard_queue.cmake"
    DEPENDS linked_queue/hazard_queue.hpp linked_queue/instrument_hazard_queue.cmake
    VERBATIM)
add_executable(hazard_queue_interleaving_test
    linked_queue/hazard_queue_interleaving_test.cpp "${instrumented_header}")
target_include_directories(hazard_queue_interleaving_test PRIVATE
    common stack "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(hazard_queue_interleaving_test PRIVATE Threads::Threads)
target_compile_options(hazard_queue_interleaving_test PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
foreach(test tail_cas_contention consumer_tail_help pause_after_head pause_before_next_publish
             reclamation_rounds buffer_handoff)
    add_test(NAME hazard_interleaving.${test} COMMAND hazard_queue_interleaving_test ${test})
    set_tests_properties(hazard_interleaving.${test} PROPERTIES TIMEOUT 90 LABELS queue_instrumented)
endforeach()

add_executable(ring_queue_test ring_queue/ring_queue_test.cpp)
add_executable(mpmc_ring_test ring_queue/ring_queue_test.cpp)
target_compile_definitions(mpmc_ring_test PRIVATE LAB05_TEST_MPMC_RING)

function(instrument_ring class file output)
    set(header "${CMAKE_CURRENT_BINARY_DIR}/instrumented_${class}.hpp")
    add_custom_command(
        OUTPUT "${header}"
        COMMAND ${CMAKE_COMMAND}
            "-DCLASS=${class}"
            "-DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/ring_queue/${file}"
            "-DOUTPUT=${header}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/ring_queue/instrument_ring_queue.cmake"
        DEPENDS "ring_queue/${file}" ring_queue/instrument_ring_queue.cmake
        VERBATIM)
    set(${output} "${header}" PARENT_SCOPE)
endfunction()

instrument_ring(MutexRingQueue mutex_ring_queue.hpp ring_mutex_header)
instrument_ring(SPSCRingQueue lock_free_SPSC_queue.hpp ring_spsc_header)
instrument_ring(CacheLineUpQueue cache_lineup_queue.hpp ring_cached_header)
instrument_ring(MPMCQueue MPMC_queue.hpp ring_mpmc_header)
add_executable(ring_rollover_test ring_queue/ring_interleaving_test.cpp
    "${ring_mutex_header}" "${ring_spsc_header}" "${ring_cached_header}")
add_executable(mpmc_ring_interleaving_test ring_queue/ring_interleaving_test.cpp
    "${ring_mpmc_header}")
target_compile_definitions(mpmc_ring_interleaving_test PRIVATE LAB05_TEST_MPMC_RING)

foreach(target ring_queue_test mpmc_ring_test ring_rollover_test mpmc_ring_interleaving_test)
    target_include_directories(${target} PRIVATE ring_queue "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(${target} PRIVATE Threads::Threads)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endforeach()

foreach(queue mutex_ring spsc_ring cached_ring mpmc_ring)
    if(queue STREQUAL "mpmc_ring")
        set(target mpmc_ring_test)
    else()
        set(target ring_queue_test)
    endif()
    foreach(test invalid_capacity basic model_reuse move_only lifetime)
        register_case(${target} ${queue}.${test} ring_queue)
    endforeach()
    if(NOT queue STREQUAL "mpmc_ring")
        register_case(${target} ${queue}.capacity_one ring_queue)
    endif()
    foreach(test spsc stress)
        register_case(${target} ${queue}.${test} ring_concurrency)
    endforeach()
    if(queue STREQUAL "mutex_ring" OR queue STREQUAL "mpmc_ring")
        foreach(test mpsc spmc mpmc)
            register_case(${target} ${queue}.${test} ring_concurrency)
        endforeach()
    endif()
    if(NOT queue STREQUAL "mpmc_ring")
        register_case(${target} ${queue}.exception ring_exception)
    endif()
endforeach()
foreach(test producer_gap consumer_gap)
    register_case(mpmc_ring_test mpmc_ring.${test} ring_interleaving)
endforeach()
foreach(test mutex_rollover spsc_rollover cached_rollover)
    add_test(NAME ring_instrumented.${test} COMMAND ring_rollover_test ${test})
    set_tests_properties(ring_instrumented.${test} PROPERTIES TIMEOUT 90 LABELS ring_instrumented)
endforeach()
foreach(test push_cas_contention pop_cas_contention rollover_transfer)
    add_test(NAME mpmc_instrumented.${test} COMMAND mpmc_ring_interleaving_test ${test})
    set_tests_properties(mpmc_instrumented.${test} PROPERTIES TIMEOUT 20 LABELS ring_instrumented)
endforeach()

option(LAB05_BUILD_BENCHMARKS "Build the Lab05 experiments" OFF)
if(LAB05_BUILD_BENCHMARKS)
    add_subdirectory(benchmarks)
endif()
