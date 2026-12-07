cmake_minimum_required(VERSION 3.16)
project(limit_order_book CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_CXX_FLAGS_RELEASE "-O3 -march=native -DNDEBUG")
set(CMAKE_CXX_FLAGS_DEBUG   "-O0 -g -fsanitize=address,undefined")
add_compile_options(-Wall -Wextra -Wpedantic -Wconversion)

add_library(lob INTERFACE)
target_include_directories(lob INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)

add_executable(lob_tests tests/test_order_book.cpp)
target_link_libraries(lob_tests PRIVATE lob)

add_executable(lob_bench bench/bench_order_book.cpp)
target_link_libraries(lob_bench PRIVATE lob)

add_executable(lob_demo examples/demo.cpp)
target_link_libraries(lob_demo PRIVATE lob)

if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    target_link_options(lob_tests PRIVATE -fsanitize=address,undefined)
    target_link_options(lob_bench PRIVATE -fsanitize=address,undefined)
    target_link_options(lob_demo  PRIVATE -fsanitize=address,undefined)
endif()

enable_testing()
add_test(NAME lob_tests COMMAND lob_tests)
