# Embeds one or more text/binary files as a C++ byte array header (and optional
# concatenated artifact via -DCONCAT_OUT=...) so source parts remain the single
# source of truth without hitting MSVC's 16KB string literal limit (C2026).
set(_inputs "")
if(DEFINED INPUT_LIST AND NOT "${INPUT_LIST}" STREQUAL "")
    set(_inputs "${INPUT_LIST}")
elseif(DEFINED INPUT AND NOT "${INPUT}" STREQUAL "")
    set(_inputs "${INPUT}")
else()
    message(FATAL_ERROR "embed_file.cmake requires -DINPUT=... or -DINPUT_LIST=...")
endif()

if(NOT DEFINED OUTPUT OR NOT DEFINED SYMBOL)
    message(FATAL_ERROR "embed_file.cmake requires -DOUTPUT=... -DSYMBOL=...")
endif()

set(_hex "")
foreach(_f IN LISTS _inputs)
    file(READ "${_f}" _part_hex HEX)
    string(APPEND _hex "${_part_hex}")
endforeach()

string(LENGTH "${_hex}" _hex_len)
math(EXPR _byte_len "${_hex_len} / 2")

if(_byte_len GREATER 0)
    string(REGEX REPLACE "([0-9a-fA-F][0-9a-fA-F])" "0x\\1," _bytes "${_hex}")
    string(REGEX REPLACE "((0x[0-9a-fA-F][0-9a-fA-F],){16})" "\\1\n    " _bytes "${_bytes}")
else()
    set(_bytes "0x00")
endif()

get_filename_component(_out_dir "${OUTPUT}" DIRECTORY)
file(MAKE_DIRECTORY "${_out_dir}")

if(DEFINED INPUT_LIST AND NOT "${INPUT_LIST}" STREQUAL "")
    set(_source_desc "${INPUT_LIST}")
else()
    set(_source_desc "${INPUT}")
endif()

set(_final "// Auto-generated from ${_source_desc} by cmake/embed_file.cmake. Do not edit.
#pragma once
#include <cstddef>

inline constexpr unsigned char ${SYMBOL}Bytes[] = {
    ${_bytes}
};
inline constexpr std::size_t ${SYMBOL}Size = ${_byte_len};
")

file(WRITE "${OUTPUT}.tmp" "${_final}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${OUTPUT}.tmp" "${OUTPUT}")
file(REMOVE "${OUTPUT}.tmp")

if(DEFINED CONCAT_OUT AND NOT "${CONCAT_OUT}" STREQUAL "")
    get_filename_component(_concat_dir "${CONCAT_OUT}" DIRECTORY)
    file(MAKE_DIRECTORY "${_concat_dir}")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E cat ${_inputs}
        OUTPUT_FILE "${CONCAT_OUT}.tmp"
        RESULT_VARIABLE _cat_rc
    )
    if(NOT _cat_rc EQUAL 0)
        message(FATAL_ERROR "embed_file.cmake failed to concatenate inputs into ${CONCAT_OUT}.tmp (rc=${_cat_rc})")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${CONCAT_OUT}.tmp" "${CONCAT_OUT}")
    file(REMOVE "${CONCAT_OUT}.tmp")
endif()
