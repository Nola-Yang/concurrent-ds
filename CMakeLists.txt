cmake_minimum_required(VERSION 3.16)
project(concurrent_ds CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_CXX_FLAGS_RELEASE "-O3")
add_compile_options(-Wall -Wextra)

# Tune for the build machine. Skip with -DNATIVE_ARCH=OFF for portable binaries.
option(NATIVE_ARCH "Build with -march=native" ON)
if(NATIVE_ARCH)
  include(CheckCXXCompilerFlag)
  check_cxx_compiler_flag("-march=native" HAS_MARCH_NATIVE)
  if(HAS_MARCH_NATIVE)
    add_compile_options(-march=native)
  endif()
endif()

find_package(Threads REQUIRED)

# Header-only library: the data structures live entirely in include/.
add_library(concurrent INTERFACE)
target_include_directories(concurrent INTERFACE ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(concurrent INTERFACE Threads::Threads)

add_executable(counter_bench bench/counter_bench.cpp)
target_include_directories(counter_bench PRIVATE ${CMAKE_SOURCE_DIR}/bench)
target_link_libraries(counter_bench PRIVATE concurrent)

add_executable(hashset_bench bench/hashset_bench.cpp)
target_include_directories(hashset_bench PRIVATE ${CMAKE_SOURCE_DIR}/bench)
target_link_libraries(hashset_bench PRIVATE concurrent)

enable_testing()
add_executable(smoke tests/smoke.cpp)
target_link_libraries(smoke PRIVATE concurrent)
add_test(NAME smoke COMMAND smoke)
