cmake_minimum_required(VERSION 3.16)
project(mz800_host_tests C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)
set(MZ_JLS_SOURCE_DIR "" CACHE PATH "Optional local Z80_JLS donor checkout")
if(MZ_JLS_SOURCE_DIR)
    set(mz_jls_SOURCE_DIR "${MZ_JLS_SOURCE_DIR}")
else()
    FetchContent_Declare(mz_jls
        GIT_REPOSITORY https://github.com/dcrespo3d/ZX-ESPectrum-Wiimote.git
        GIT_TAG a4daa30ac6374c588ab37c53a3d9aacb68fd6824)
    FetchContent_GetProperties(mz_jls)
    if(NOT mz_jls_POPULATED)
        FetchContent_Populate(mz_jls)
    endif()
endif()

set(MZ_SRC ${CMAKE_CURRENT_LIST_DIR}/../../src)
set(MZ700_SRC ${MZ_SRC}/mz700)
set(MZ800_SRC ${MZ_SRC}/mz800)
add_executable(mz800_tests
    test.cpp
    ${MZ800_SRC}/Machine.cpp
    ${MZ700_SRC}/CpuJls.cpp
    ${mz_jls_SOURCE_DIR}/src/Z80_JLS.cpp
)
target_include_directories(mz800_tests PRIVATE
    ${MZ_SRC}
    ${MZ700_SRC}
    ${MZ800_SRC}
    ${mz_jls_SOURCE_DIR}/include
)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(mz800_tests PRIVATE -O2 -w)
endif()
enable_testing()
add_test(NAME mz800_core COMMAND mz800_tests)
