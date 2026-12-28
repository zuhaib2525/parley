cmake_minimum_required(VERSION 3.20)
project(parley CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
# Assertions stay on. A server that goes on after one has failed is worse than a slow one.
string(REPLACE "-DNDEBUG" "" CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE}")

option(PARLEY_SANITIZE "Build with the address and undefined behaviour sanitizers" OFF)
add_compile_options(-Wall -Wextra -Wno-missing-field-initializers)
if(PARLEY_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all)
  add_link_options(-fsanitize=address,undefined)
endif()

find_package(Threads REQUIRED)

add_library(parley src/codec.cc src/disk.cc src/node.cc src/replica.cc src/storage.cc src/store.cc)
add_library(parley_world sim/disk.cc sim/linear.cc sim/world.cc)
target_link_libraries(parley_world PUBLIC parley)

add_executable(parley-sim sim/main.cc)
target_link_libraries(parley-sim PRIVATE parley_world Threads::Threads)

add_executable(parley-server server/main.cc server/net.cc)
target_link_libraries(parley-server PRIVATE parley)
add_executable(parley-client server/client.cc server/net.cc)
target_link_libraries(parley-client PRIVATE parley parley_world)

enable_testing()
add_executable(unit_test tests/unit_test.cc)
target_link_libraries(unit_test PRIVATE parley_world)
add_test(NAME unit COMMAND unit_test)
add_test(NAME simulation COMMAND parley-sim --runs 1000)
add_test(NAME cluster COMMAND ${CMAKE_SOURCE_DIR}/tests/cluster_test.py $<TARGET_FILE_DIR:parley-server>)
