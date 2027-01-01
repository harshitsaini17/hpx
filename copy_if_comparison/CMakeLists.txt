# Copyright (c) 2027 Harshit Saini
#
# SPDX-License-Identifier: BSL-1.0
# Distributed under the Boost Software License, Version 1.0. (See accompanying
# file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

cmake_minimum_required(VERSION 3.20)
project(segmented_copy_if_study CXX)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(HPX REQUIRED)

# one file for each element type, GCC needs several GB for all of them together
add_executable(
  copy_if_study src/main.cpp src/type_big.cpp src/type_double.cpp
                src/type_int.cpp src/type_string.cpp
)
# the headers of PR 9219 come before those of HPX
target_include_directories(
  copy_if_study BEFORE PRIVATE ${PROJECT_SOURCE_DIR}/third_party/pr9219
                               ${PROJECT_SOURCE_DIR}/src
)
target_link_libraries(
  copy_if_study PRIVATE HPX::hpx HPX::wrap_main HPX::partitioned_vector_component
)

# less memory for the compiler, the generated code is the same
option(STUDY_LOW_MEMORY "Let GCC collect garbage more often" OFF)
if(STUDY_LOW_MEMORY AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  target_compile_options(
    copy_if_study PRIVATE --param=ggc-min-expand=20
                          --param=ggc-min-heapsize=65536
  )
endif()
