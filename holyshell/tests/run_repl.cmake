# run_repl.cmake -- run a scripted HolyShell session and compare its output.
#
#   cmake -DSHELL=<holyshell> -DINPUT=<session> -DEXPECT=<expected> -P run_repl.cmake
#
# The session is piped in on stdin, which is how the REPL is meant to be
# scriptable. Both sides are normalised (CRLF -> LF, trailing blank lines
# dropped) so the check does not depend on the host's line endings.
cmake_minimum_required(VERSION 3.16)

foreach(var SHELL INPUT EXPECT)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "run_repl.cmake: ${var} is required")
  endif()
endforeach()

execute_process(
  COMMAND "${SHELL}"
  INPUT_FILE "${INPUT}"
  OUTPUT_VARIABLE out
  ERROR_VARIABLE err
  RESULT_VARIABLE rc
)

function(normalise text outvar)
  string(REPLACE "\r\n" "\n" t "${text}")
  string(REPLACE "\r" "\n" t "${t}")
  # drop trailing whitespace-only lines, keep interior ones
  string(REGEX REPLACE "( *\n)+$" "\n" t "${t}")
  set(${outvar} "${t}" PARENT_SCOPE)
endfunction()

normalise("${out}" got)
file(READ "${EXPECT}" want_raw)
normalise("${want_raw}" want)

if(NOT rc EQUAL 0)
  message(FATAL_ERROR
    "holyshell exited ${rc}\n--- stdout ---\n${got}\n--- stderr ---\n${err}")
endif()

if(NOT got STREQUAL want)
  message(FATAL_ERROR
    "holyshell REPL output mismatch\n--- expected ---\n${want}\n--- got ---\n${got}\n--- stderr ---\n${err}")
endif()
