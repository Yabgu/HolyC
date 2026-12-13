# run_diff.cmake -- compile-and-run a HolyC program both ways and compare.
#
#   cmake -DHCC=<hcc> -DSRC=<file.HC> [-DARGS=a;b;c] [-DEXPECT=<file>] -P run_diff.cmake
#
# The point of the milestone is that `hcc run` (JIT, with clean interpreter
# fallback) and `hcc interp` (reference interpreter) agree on every program.
# This script is that check: it runs both, requires identical stdout, and can
# additionally pin the expected transcript so a drift in *both* engines is
# still a failure rather than a silent match.
#
# The temp file is created under the build tree so a test that writes never
# depends on the current directory.
cmake_minimum_required(VERSION 3.16)

foreach(var HCC SRC)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "run_diff.cmake: ${var} is required")
  endif()
endforeach()

if(NOT DEFINED ARGS)
  set(ARGS "")
endif()

function(run_one mode outvar errvar rcvar)
  execute_process(
    COMMAND "${HCC}" ${mode} "${SRC}" ${ARGS}
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err
    RESULT_VARIABLE rc
  )
  string(REPLACE "\r\n" "\n" out "${out}")
  string(REPLACE "\r" "\n" out "${out}")
  string(REPLACE "\r\n" "\n" err "${err}")
  set(${outvar} "${out}" PARENT_SCOPE)
  set(${errvar} "${err}" PARENT_SCOPE)
  set(${rcvar} "${rc}" PARENT_SCOPE)
endfunction()

run_one(run jit_out jit_err jit_rc)
run_one(interp int_out int_err int_rc)

if(NOT jit_rc EQUAL 0)
  message(FATAL_ERROR
    "hcc run failed (exit ${jit_rc}): ${SRC}\n--- stdout ---\n${jit_out}\n--- stderr ---\n${jit_err}")
endif()

if(NOT int_rc EQUAL 0)
  message(FATAL_ERROR
    "hcc interp failed (exit ${int_rc}): ${SRC}\n--- stdout ---\n${int_out}\n--- stderr ---\n${int_err}")
endif()

if(NOT jit_out STREQUAL int_out)
  message(FATAL_ERROR
    "compiled and interpreted output differ: ${SRC}\n--- run (jit) ---\n${jit_out}\n--- interp ---\n${int_out}")
endif()

if(DEFINED EXPECT)
  file(READ "${EXPECT}" want_raw)
  string(REPLACE "\r\n" "\n" want "${want_raw}")
  string(REPLACE "\r" "\n" want "${want}")
  if(NOT jit_out STREQUAL want)
    message(FATAL_ERROR
      "output does not match ${EXPECT}\n--- expected ---\n${want}\n--- got ---\n${jit_out}")
  endif()
endif()
