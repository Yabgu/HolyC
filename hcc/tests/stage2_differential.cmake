# stage2_differential.cmake -- Stage 2 must agree with hcc on every sample.
#
#   cmake -DHCC=<hcc> -DSRC=<holyc.HC> -DSTAGE2=<stage2.hcb>
#         -DTESTS=<hcc/tests> -DEXAMPLES=<hcc/examples> -DOUT=<dir>
#         -P stage2_differential.cmake
#
# For each program: `hcc run` gives the reference output (the language's own
# semantics). Stage 2 compiles the program to an image, the image runs, and the
# two transcripts must match exactly. A compiler that agreed with itself while
# both copies were wrong would still fail here, because the reference is hcc.

foreach(var HCC SRC STAGE2 TESTS EXAMPLES OUT)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "stage2_differential: -D${var} is required")
  endif()
endforeach()

file(MAKE_DIRECTORY "${OUT}")

# name|directory|extra-argument ("-" = none, "@io" = a temp file inside OUT)
set(PROGRAMS
  "hello|${TESTS}|-"
  "fib|${TESTS}|-"
  "core|${TESTS}|-"
  "params|${TESTS}|-"
  "mix|${TESTS}|-"
  "stage0_prep|${TESTS}|-"
  "stage0_ptr_class|${TESTS}|-"
  "stage0_switch|${TESTS}|-"
  "stage0_io|${TESTS}|@io"
  "gcd|${EXAMPLES}|-"
  "collatz|${EXAMPLES}|-"
  "primes|${EXAMPLES}|-"
)

set(failures 0)
set(checked 0)

foreach(entry IN LISTS PROGRAMS)
  string(REPLACE "|" ";" parts "${entry}")
  list(GET parts 0 name)
  list(GET parts 1 dir)
  list(GET parts 2 extra)
  set(src "${dir}/${name}.HC")

  if(NOT EXISTS "${src}")
    message(FATAL_ERROR "stage2_differential: missing ${src}")
  endif()

  if(extra STREQUAL "@io")
    # The I/O test writes a file, so it gets a path inside the build tree and
    # the same argument is handed to both engines.
    set(iofile "${OUT}/${name}_io.txt")
    execute_process(COMMAND "${HCC}" run "${src}" "${iofile}"
      RESULT_VARIABLE rrc OUTPUT_VARIABLE ref ERROR_VARIABLE rerr)
    set(guest_args "${iofile}")
  elseif(extra STREQUAL "-")
    execute_process(COMMAND "${HCC}" run "${src}"
      RESULT_VARIABLE rrc OUTPUT_VARIABLE ref ERROR_VARIABLE rerr)
    set(guest_args "")
  else()
    message(FATAL_ERROR "stage2_differential: unknown extra argument '${extra}'")
  endif()
  if(NOT rrc EQUAL 0)
    message(FATAL_ERROR "stage2_differential: hcc failed on ${name} (${rrc})\n${rerr}")
  endif()

  set(hcb "${OUT}/${name}.stage2.hcb")
  execute_process(
    COMMAND "${HCC}" run "${SRC}" exec "${STAGE2}" -- compile "${src}" -o "${hcb}"
    RESULT_VARIABLE crc OUTPUT_VARIABLE cout ERROR_VARIABLE cerr)
  if(NOT crc EQUAL 0)
    message(FATAL_ERROR "stage2_differential: stage2 cannot compile ${name} (${crc})\n${cout}${cerr}")
  endif()

  if(extra STREQUAL "-")
    execute_process(COMMAND "${HCC}" run "${SRC}" exec "${hcb}"
      RESULT_VARIABLE xrc OUTPUT_VARIABLE got ERROR_VARIABLE xerr)
  else()
    execute_process(COMMAND "${HCC}" run "${SRC}" exec "${hcb}" -- "${guest_args}"
      RESULT_VARIABLE xrc OUTPUT_VARIABLE got ERROR_VARIABLE xerr)
  endif()
  if(NOT xrc EQUAL 0)
    message(FATAL_ERROR "stage2_differential: ${name} image failed to run (${xrc})\n${got}${xerr}")
  endif()

  # Line endings are not part of a transcript; standardise before comparing.
  string(REPLACE "\r\n" "\n" ref "${ref}")
  string(REPLACE "\r\n" "\n" got "${got}")
  if(NOT ref STREQUAL got)
    message(FATAL_ERROR "stage2_differential: ${name} output differs\n--- hcc ---\n${ref}\n--- stage2 ---\n${got}")
  endif()
  math(EXPR checked "${checked} + 1")
endforeach()

message(STATUS "stage2_differential: ${checked} programs agree with hcc")
