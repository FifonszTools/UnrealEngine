# Copyright Epic Games, Inc. All Rights Reserved.
#
# Builds rl5-expected-outputs, which writes the files under the suite
# directory's rl5expected/ that the plugin's evaluation test compares the
# RL5Module wrappers' outputs with, bit for bit: the standalone RigLogic 5
# library at the revision DNA3VendoredRevisions.h records, built with the
# dependencies that checkout pins itself (its N2IO and DNA3 are the header's
# or ancestors of them, as vendoring requires; its PolyAlloc is not the engine's), evaluated
# over a suite rig's DNA3 twin. The files are generated data and stay beside
# the suite, outside the depot.
#
#   cmake -S Source/RL5ExpectedOutputs -B <build> -G Ninja -DCMAKE_BUILD_TYPE=Release
#         -DRL5_SOURCE_DIR=<RigLogic5 checkout at the pinned revision>
#   cmake --build <build> --target rl5-expected-outputs
#   <build>/rl5-expected-outputs [--compact] <suite>/dna3/<rig>.dna3 <suite>/rl5expected/<rig>.rl5expected
#
# The twin is the one the test reads (DNA3_TEST_SUITE_DIR), converted by
# dna-to-dna3 of the DNA3Tools revision the header records. Build with the
# toolchain UnrealBuildTool compiles the plugin with and, where the target
# compiles RL5Lib under an /arch, with that flag (CMAKE_CXX_FLAGS): the
# library's options below are RL5Lib.Build.cs's definitions, so both builds
# hold the same instruction sets, resolve a request to the same kernels and
# compile the code around them alike.
cmake_minimum_required(VERSION 3.15)
project(RL5ExpectedOutputs LANGUAGES C CXX)

set(RL5_SOURCE_DIR "" CACHE PATH "RigLogic 5 checkout at the revision DNA3VendoredRevisions.h records")
if(NOT IS_DIRECTORY "${RL5_SOURCE_DIR}")
    message(FATAL_ERROR "RL5_SOURCE_DIR names no directory: ${RL5_SOURCE_DIR}")
endif()

set(READ_ONLY_SOURCE_TREE ON CACHE BOOL "" FORCE)
set(RL5_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(RL5_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(RL5_AUTODETECT_SSE ON CACHE BOOL "" FORCE)
set(RL5_AUTODETECT_AVX ON CACHE BOOL "" FORCE)
set(RL5_AUTODETECT_AVX2 ON CACHE BOOL "" FORCE)
set(RL5_AUTODETECT_AVX512 ON CACHE BOOL "" FORCE)
set(RL5_AUTODETECT_FMA ON CACHE BOOL "" FORCE)
set(RL5_AUTODETECT_NEON ON CACHE BOOL "" FORCE)
set(RL5_AUTODETECT_HALF_FLOATS OFF CACHE BOOL "" FORCE)
set(RL5_BUILD_WITH_HALF_FLOATS ON CACHE BOOL "" FORCE)
set(RL5_BUILD_WITH_FP_REGIONS ON CACHE BOOL "" FORCE)
add_subdirectory("${RL5_SOURCE_DIR}" riglogic5)

add_executable(rl5-expected-outputs Main.cpp)
target_include_directories(rl5-expected-outputs PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../RigLogic5Tests/Private")
target_link_libraries(rl5-expected-outputs PRIVATE RigLogic5::riglogic5 DNA3::dna3algo)
