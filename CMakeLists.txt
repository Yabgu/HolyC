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

# ------------------------------------------------- Stage 0 differential tests
# Each of these compiles and runs a program through `hcc run` (JIT, with a
# clean interpreter fallback for what the integer backend cannot emit) and
# through `hcc interp`, then requires byte-identical stdout. Most also pin the
# transcript, so a change that moves both engines together is still a failure.
# run_diff.cmake does the comparison; see hcc/tests/run_diff.cmake.
set(HOLYC_RUN_DIFF "${HOLYC_TESTS}/run_diff.cmake")

function(holyc_stage0_diff name src)
  add_test(NAME ${name}
    COMMAND ${CMAKE_COMMAND}
      -DHCC=$<TARGET_FILE:hcc>
      -DSRC=${HOLYC_TESTS}/${src}
      -DEXPECT=${HOLYC_TESTS}/${ARGN}
      -P ${HOLYC_RUN_DIFF})
endfunction()

holyc_stage0_diff(stage0_prep      stage0_prep.HC      stage0_prep.expected.txt)
holyc_stage0_diff(stage0_ptr_class stage0_ptr_class.HC stage0_ptr_class.expected.txt)
holyc_stage0_diff(stage0_switch    stage0_switch.HC    stage0_switch.expected.txt)

# The I/O test writes a file, so it is given a path inside the build tree and
# only the engine-agreement guarantee is pinned (its transcript contains the
# path's size, which is stable, and its content, which is not path-dependent;
# the argument is what makes the two runs agree).
add_test(NAME stage0_io
  COMMAND ${CMAKE_COMMAND}
    -DHCC=$<TARGET_FILE:hcc>
    -DSRC=${HOLYC_TESTS}/stage0_io.HC
    -DEXPECT=${HOLYC_TESTS}/stage0_io.expected.txt
    "-DARGS=${CMAKE_CURRENT_BINARY_DIR}/stage0_io_tmp.txt"
    -P ${HOLYC_RUN_DIFF})

# argv and Exit(code). Differential on both counts, plus the exit status.
add_test(NAME stage0_argv
  COMMAND ${CMAKE_COMMAND}
    -DHCC=$<TARGET_FILE:hcc>
    -DSRC=${HOLYC_TESTS}/stage0_argv.HC
    "-DARGS=one;two three"
    -P ${HOLYC_RUN_DIFF})

# switch must be emitted natively: `interp:` listing nothing proves it.
add_test(NAME stage0_switch_native
  COMMAND hcc jitinfo "${HOLYC_TESTS}/stage0_switch.HC")
set_tests_properties(stage0_switch_native PROPERTIES
  PASS_REGULAR_EXPRESSION "interp: \\(none\\)")

# A pointer/class program has no native form yet, so it must fall back cleanly
# (and, per the differential tests above, still produce identical output).
add_test(NAME stage0_ptr_class_fallback
  COMMAND hcc jitinfo "${HOLYC_TESTS}/stage0_ptr_class.HC")
set_tests_properties(stage0_ptr_class_fallback PROPERTIES
  PASS_REGULAR_EXPRESSION "interp:.*Main")

# Preprocessor guards: a cycle and a missing target are diagnostics, not hangs.
add_test(NAME stage0_include_cycle
  COMMAND hcc lex "${HOLYC_TESTS}/pp_cycle.HC")
set_tests_properties(stage0_include_cycle PROPERTIES
  PASS_REGULAR_EXPRESSION "include cycle")

add_test(NAME stage0_include_missing
  COMMAND hcc lex "${HOLYC_TESTS}/pp_missing.HC")
set_tests_properties(stage0_include_missing PROPERTIES
  PASS_REGULAR_EXPRESSION "cannot find")

# #include resolves beside the including file, so the fixtures work from any
# working directory - including the build tree ctest runs in.
add_test(NAME stage0_include_relative
  COMMAND hcc run "${HOLYC_TESTS}/stage0_prep.HC")
set_tests_properties(stage0_include_relative PROPERTIES
  PASS_REGULAR_EXPRESSION "greet=included!")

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

# ------------------------------------------- Stage 1 self-hosting bootstrap
# Stage 1 is the HolyC compiler written in HolyC (stage1/holyc.HC). The Stage 0
# `hcc` compiles it to stage2.hcb, stage2 compiles the same source to
# stage3.hcb, and the two images must be byte-identical: the fixed point that
# proves HolyC compiles HolyC. `stage1_bootstrap` additionally checks that
# Stage 2 reproduces hcc's own output for every sample program.
#
# The bootstrap is a deep computation -- a bytecode VM, inside the Stage 0
# interpreter, running a compiler over its own ten-thousand-line source -- so
# it is annotated with a generous TIMEOUT. It is small and self-contained: no
# external toolchain, no network, read-only against the source tree.
set(HOLYC_STAGE1  "${CMAKE_CURRENT_SOURCE_DIR}/stage1")
set(HOLYC_STAGE1_OUT "${CMAKE_CURRENT_BINARY_DIR}/stage1")
file(MAKE_DIRECTORY "${HOLYC_STAGE1_OUT}")

# Stage 1 -> Stage 2. Left in the build tree for the later stages to use.
add_test(NAME stage1_self_compile
  COMMAND hcc run "${HOLYC_STAGE1}/holyc.HC"
          compile "${HOLYC_STAGE1}/holyc.HC"
          -o "${HOLYC_STAGE1_OUT}/stage2.hcb")
set_tests_properties(stage1_self_compile PROPERTIES
  TIMEOUT 3600
  PASS_REGULAR_EXPRESSION "")

# Stage 2 -> Stage 3, then the byte-for-byte fixed point. This is the check the
# milestone is about, so it stands on its own (run_diff.cmake does the work).
add_test(NAME stage1_fixed_point
  COMMAND ${CMAKE_COMMAND}
    -DHCC=$<TARGET_FILE:hcc>
    -DSRC=${HOLYC_STAGE1}/holyc.HC
    -DSTAGE2=${HOLYC_STAGE1_OUT}/stage2.hcb
    -DSTAGE3=${HOLYC_STAGE1_OUT}/stage3.hcb
    -P ${HOLYC_TESTS}/stage1_fixed_point.cmake)
set_tests_properties(stage1_fixed_point PROPERTIES
  TIMEOUT 7200
  DEPENDS stage1_self_compile)

# Stage 2 must reproduce hcc's output for every sample program.
add_test(NAME stage2_differential
  COMMAND ${CMAKE_COMMAND}
    -DHCC=$<TARGET_FILE:hcc>
    -DSRC=${HOLYC_STAGE1}/holyc.HC
    -DSTAGE2=${HOLYC_STAGE1_OUT}/stage2.hcb
    -DTESTS=${HOLYC_TESTS}
    -DEXAMPLES=${HOLYC_EXAMPLES}
    -DOUT=${HOLYC_STAGE1_OUT}
    -P ${HOLYC_TESTS}/stage2_differential.cmake)
set_tests_properties(stage2_differential PROPERTIES
  TIMEOUT 7200
  DEPENDS stage1_self_compile)
