find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(lab "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(generated "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(inputs "${CMAKE_CURRENT_SOURCE_DIR}/scripts/generate.py"
    "${lab}/ring_queue/lock_free_SPSC_queue.hpp" "${lab}/stack/retired_list.hpp"
    "${lab}/stack/retired_treiber_stack.hpp" "${lab}/linked_queue/hazard_queue.hpp"
    "${lab}/ring_queue/MPMC_queue.hpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${inputs})
execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/generate.py"
    --lab "${lab}" --output "${generated}" COMMAND_ERROR_IS_FATAL ANY)

function(benchmark_target name)
    add_executable(${name} benchmark.cpp)
    target_include_directories(${name} PRIVATE "${generated}" "${CMAKE_CURRENT_SOURCE_DIR}"
        "${lab}/common" "${lab}/stack" "${lab}/linked_queue" "${lab}/ring_queue")
    target_link_libraries(${name} PRIVATE Threads::Threads)
    target_compile_options(${name} PRIVATE -Wall -Wextra -Wpedantic)
endfunction()

benchmark_target(lab05_bench)
benchmark_target(lab05_cas_probe)
target_include_directories(lab05_cas_probe BEFORE PRIVATE "${generated}/cas")
target_compile_definitions(lab05_cas_probe PRIVATE BENCH_CAS)
foreach(policy every 2H 4H 8H)
    if(NOT policy STREQUAL "2H")
        benchmark_target(lab05_bench_${policy})
        target_include_directories(lab05_bench_${policy} BEFORE PRIVATE "${generated}/${policy}")
        target_compile_definitions(lab05_bench_${policy} PRIVATE BENCH_RECLAIM_ONLY)
    endif()
    benchmark_target(lab05_trace_${policy})
    target_include_directories(lab05_trace_${policy} BEFORE PRIVATE "${generated}/${policy}-trace")
    target_compile_definitions(lab05_trace_${policy} PRIVATE BENCH_RECLAIM_ONLY BENCH_TRACE)
endforeach()
