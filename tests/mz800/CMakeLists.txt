cmake_minimum_required(VERSION 3.16)
project(mz800_host_tests C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(MZ_SRC ${CMAKE_CURRENT_LIST_DIR}/../../src)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/MzZ80.cmake)
enable_testing()

# The same tests with either CPU: CORE is the one of RP2350 (here in C), JLS
# that of RP2040.
foreach(backend CORE JLS)
    set(MZ_Z80_BACKEND ${backend})
    set(target mz800_tests_${backend})
    add_executable(${target}
        test.cpp
        ${MZ_SRC}/mz800/Machine.cpp)
    target_include_directories(${target} PRIVATE ${MZ_SRC} ${MZ_SRC}/mz800)
    mz_add_z80(${target} ${MZ_SRC}/mz700)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_compile_options(${target} PRIVATE -O2 -w)
    endif()
    add_test(NAME mz800_${backend} COMMAND ${target})
endforeach()
