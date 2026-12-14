# stage1_fixed_point.cmake -- Stage 2 -> Stage 3, then byte-for-byte equality.
#
#   cmake -DHCC=<hcc> -DSRC=<holyc.HC> -DSTAGE2=<stage2.hcb> -DSTAGE3=<stage3.hcb>
#         -P stage1_fixed_point.cmake
#
# Stage 2 is produced by the `stage1_self_compile` test. This script makes
# Stage 2 compile the same source again, and requires the resulting image to be
# identical to the one Stage 0 produced. That equality is the fixed point: from
# Stage 2 onwards, HolyC compiles HolyC.

foreach(var HCC SRC STAGE2 STAGE3)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "stage1_fixed_point: -D${var} is required")
  endif()
endforeach()

if(NOT EXISTS "${STAGE2}")
  message(FATAL_ERROR "stage1_fixed_point: ${STAGE2} is missing (run stage1_self_compile first)")
endif()

# Stage 2 compiles Stage 1 to stage3.hcb.
execute_process(
  COMMAND "${HCC}" run "${SRC}" exec "${STAGE2}" -- compile "${SRC}" -o "${STAGE3}"
  RESULT_VARIABLE rc
  OUTPUT_VARIABLE out
  ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "stage1_fixed_point: stage2 failed to compile the compiler (${rc})\n${out}${err}")
endif()
if(NOT EXISTS "${STAGE3}")
  message(FATAL_ERROR "stage1_fixed_point: stage3 image was not written")
endif()

file(SIZE "${STAGE2}" size2)
file(SIZE "${STAGE3}" size3)
if(NOT size2 EQUAL size3)
  message(FATAL_ERROR "stage1_fixed_point: sizes differ: stage2=${size2} stage3=${size3}")
endif()

file(SHA256 "${STAGE2}" hash2)
file(SHA256 "${STAGE3}" hash3)
if(NOT hash2 STREQUAL hash3)
  message(FATAL_ERROR "stage1_fixed_point: images differ\n  stage2 ${hash2}\n  stage3 ${hash3}")
endif()

message(STATUS "fixed point reached: stage2 == stage3 (${size2} bytes, sha256 ${hash2})")
