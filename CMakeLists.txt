cmake_minimum_required(VERSION 3.14)
project(MatchingEngine CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Release flags: optimise + enable x86 intrinsics for RDTSC
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    add_compile_options(-O3 -march=native -g)
endif()

# RelWithDebInfo: good for profiling (keeps perf data)
if(CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo")
    add_compile_options(-O2 -march=native -g)
endif()

# Profile: for gprof profiling (simpler, no sudo needed)
if(CMAKE_BUILD_TYPE STREQUAL "Profile")
    add_compile_options(-O3 -march=native -g -pg)
    add_link_options(-pg)
endif()

set(SQLITE_SRC ${CMAKE_SOURCE_DIR}/third_party/sqlite/sqlite3.c)
if(EXISTS ${SQLITE_SRC})
    add_library(sqlite3_lib STATIC ${SQLITE_SRC})
    target_include_directories(sqlite3_lib PUBLIC ${CMAKE_SOURCE_DIR}/third_party/sqlite)
    set(HAVE_SQLITE3 TRUE)
    message(STATUS "SQLite: using vendored amalgamation (3.49.1)")
else()
    set(HAVE_SQLITE3 FALSE)
    message(STATUS "SQLite: not found, DB persistence disabled")
endif()

set(ENGINE_SOURCES
    engine/core/book/price_ladder.cpp
    engine/core/matching/matching_engine.cpp
    engine/core/matching/metrics.cpp
    engine/core/io/simulation.cpp
    engine/core/io/trade_store.cpp
    engine/bench/book/price_ladder_map.cpp
    engine/bench/matching/matching_engine_mutex.cpp
)

add_library(engine_lib STATIC ${ENGINE_SOURCES})
target_include_directories(engine_lib PUBLIC ${CMAKE_SOURCE_DIR})

if(HAVE_SQLITE3)
    target_compile_definitions(engine_lib PUBLIC HAVE_SQLITE3)
    target_link_libraries(engine_lib PUBLIC sqlite3_lib)
endif()

add_executable(engine main.cpp)
target_link_libraries(engine PRIVATE engine_lib)

include(FetchContent)
FetchContent_Declare(
    googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.14.0.zip
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

enable_testing()

file(GLOB TEST_SOURCES tests/*.cpp)
add_executable(tests ${TEST_SOURCES})
target_link_libraries(tests PRIVATE engine_lib GTest::gtest_main)

include(GoogleTest)
gtest_discover_tests(tests)
