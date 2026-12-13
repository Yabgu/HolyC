# CMakeLists.txt -- build libholyc, the hcc CLI, HolyShell, and the Phase 0
# host-runtime tests, on Windows (MSVC, x64) and Linux (GCC/Clang, SysV x64).
#
#   cmake -S . -B build
#   cmake --build build
#   ctest --test-dir build --output-on-failure
#
# Everything is pure C99 and depends only on libc. No TempleOS checkout, no
# external compiler, no assembler.
cmake_minimum_required(VERSION 3.16)

project(HolyC C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

set(HOLYC_LIBHOLYC_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/libholyc/include")
set(HOLYC_SPIKE_INCLUDE   "${CMAKE_CURRENT_SOURCE_DIR}/spike/include")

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

# ------------------------------------------------------------ libholyc
# Static library: front end, interpreter, JIT. hcrt and the executable arena
# live in spike/ and are compiled in, so a consumer links one thing.
add_library(libholyc STATIC
  libholyc/src/hc_front.c
  libholyc/src/hc_interp.c
  libholyc/src/hc_jit.c
  spike/src/hcrt.c
  spike/src/jit.c
)
target_include_directories(libholyc PUBLIC
  "${HOLYC_LIBHOLYC_INCLUDE}"
  "${HOLYC_SPIKE_INCLUDE}"
)
holyc_warnings(libholyc)

# sqrt/floor/pow/sin/... live in libm on Linux.
if(UNIX AND NOT APPLE)
  target_link_libraries(libholyc PUBLIC m)
endif()

# ---------------------------------------------------------------- hcc
add_executable(hcc hcc/hcc_main.c)
target_link_libraries(hcc PRIVATE libholyc)
holyc_warnings(hcc)

# ---------------------------------------------------------- holyshell
add_executable(holyshell holyshell/main.c)
target_link_libraries(holyshell PRIVATE libholyc)
holyc_warnings(holyshell)

# ---------------------------------------------------------- hcrt_test
add_executable(hcrt_test spike/tests/test_main.c)
target_link_libraries(hcrt_test PRIVATE libholyc)
holyc_warnings(hcrt_test)

# Proves the library keeps no shared mutable state: two programs, two
# interpreters and two JITs run interleaved in one process.
add_executable(libholyc_session_test libholyc/tests/test_session.c)
target_link_libraries(libholyc_session_test PRIVATE libholyc)
holyc_warnings(libholyc_session_test)

# ---------------------------------------------------------------- tests
enable_testing()

add_test(NAME hcrt_test COMMAND hcrt_test)
add_test(NAME libholyc_session_test COMMAND libholyc_session_test)

set(HOLYC_TESTS    "${CMAKE_CURRENT_SOURCE_DIR}/hcc/tests")
set(HOLYC_EXAMPLES "${CMAKE_CURRENT_SOURCE_DIR}/hcc/examples")

# End-to-end: lex, then compile-and-run a HolyC program.
add_test(NAME hcc_run_hello
  COMMAND hcc run "${HOLYC_TESTS}/hello.HC")
set_tests_properties(hcc_run_hello PROPERTIES
  PASS_REGULAR_EXPRESSION "Hello, HolyC!")

add_test(NAME hcc_lex_fixture
  COMMAND hcc lex "${HOLYC_TESTS}/lex_fixture.HC")
set_tests_properties(hcc_lex_fixture PROPERTIES
  PASS_REGULAR_EXPRESSION "[0-9]+ tokens")

# JIT and interpreter must agree; these two commands are what makes that
# checkable, so both are exercised.
add_test(NAME hcc_interp_hello
  COMMAND hcc interp "${HOLYC_TESTS}/hello.HC")
set_tests_properties(hcc_interp_hello PROPERTIES
  PASS_REGULAR_EXPRESSION "Hello, HolyC!")

add_test(NAME hcc_jitinfo_fib
  COMMAND hcc jitinfo "${HOLYC_TESTS}/fib.HC")
set_tests_properties(hcc_jitinfo_fib PROPERTIES
  PASS_REGULAR_EXPRESSION "jit:.*Fib\\(")

# ---------------------------------------------------------- holyshell
add_test(NAME holyshell_script
  COMMAND holyshell "${HOLYC_TESTS}/hello.HC")
set_tests_properties(holyshell_script PROPERTIES
  PASS_REGULAR_EXPRESSION "Hello, HolyC!")

add_test(NAME holyshell_script_interp
  COMMAND holyshell --interp "${HOLYC_TESTS}/hello.HC")
set_tests_properties(holyshell_script_interp PROPERTIES
  PASS_REGULAR_EXPRESSION "Hello, HolyC!")

add_test(NAME holyshell_example_gcd
  COMMAND holyshell "${HOLYC_EXAMPLES}/gcd.HC")
set_tests_properties(holyshell_example_gcd PROPERTIES
  PASS_REGULAR_EXPRESSION "gcd\\(1071,462\\)=21")

# Piped REPL session: definitions accumulate, expressions echo, :funs reports
# JIT state, a multi-line block runs, :reset empties the session.
add_test(NAME holyshell_repl
  COMMAND ${CMAKE_COMMAND}
    -DSHELL=$<TARGET_FILE:holyshell>
    -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/holyshell/tests/repl_session.txt
    -DEXPECT=${CMAKE_CURRENT_SOURCE_DIR}/holyshell/tests/repl_expected.txt
    -P ${CMAKE_CURRENT_SOURCE_DIR}/holyshell/tests/run_repl.cmake)
