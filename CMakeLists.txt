# CMakeLists.txt -- build the standalone HolyC front end (hcc) and the
# Phase 0 host runtime tests (hcrt_test) on Windows (MSVC, x64) and Linux
# (GCC/Clang, SysV x64).
#
#   cmake -S . -B build
#   cmake --build build
#   ctest --test-dir build --output-on-failure
#
# Both targets are pure C99 and depend only on libc. No TempleOS checkout,
# no external compiler, no assembler.
cmake_minimum_required(VERSION 3.16)

project(HolyC C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

set(HOLYC_SPIKE_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/spike/include")

# Fixed 64-bit layout: the JIT emits x86-64 machine code with the C ABI of
# the host, so a 32-bit build would emit nonsense. Refuse early and clearly.
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR
    "HolyC requires a 64-bit target: the JIT emits x86-64 code "
    "(detected ${CMAKE_SIZEOF_VOID_P}-byte pointers).")
endif()

# Shared warning posture. /W4 on MSVC, -Wall -Wextra elsewhere.
function(holyc_warnings target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4)
    target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra)
  endif()
endfunction()

# ---------------------------------------------------------------- hcc
add_executable(hcc
  hcc/hcc.c
  spike/src/jit.c
)
target_include_directories(hcc PRIVATE "${HOLYC_SPIKE_INCLUDE}")
holyc_warnings(hcc)

# hcc calls sqrt/floor/pow from <math.h>; those live in libm on Linux.
if(UNIX AND NOT APPLE)
  target_link_libraries(hcc PRIVATE m)
endif()

# ---------------------------------------------------------- hcrt_test
add_executable(hcrt_test
  spike/tests/test_main.c
  spike/src/hcrt.c
  spike/src/jit.c
)
target_include_directories(hcrt_test PRIVATE "${HOLYC_SPIKE_INCLUDE}")
holyc_warnings(hcrt_test)

if(UNIX AND NOT APPLE)
  target_link_libraries(hcrt_test PRIVATE m)
endif()

# ---------------------------------------------------------------- tests
enable_testing()

add_test(NAME hcrt_test COMMAND hcrt_test)

# End-to-end: lex, then compile-and-run a HolyC program.
add_test(NAME hcc_run_hello
  COMMAND hcc run "${CMAKE_CURRENT_SOURCE_DIR}/hcc/tests/hello.HC")
set_tests_properties(hcc_run_hello PROPERTIES
  PASS_REGULAR_EXPRESSION "Hello, HolyC!")

add_test(NAME hcc_lex_fixture
  COMMAND hcc lex "${CMAKE_CURRENT_SOURCE_DIR}/hcc/tests/lex_fixture.HC")
set_tests_properties(hcc_lex_fixture PROPERTIES
  PASS_REGULAR_EXPRESSION "[0-9]+ tokens")
