# Embeds a text/binary file as a C++ byte array header so the source file remains
# the single source of truth without hitting MSVC's 16KB string literal limit (C2026).
if(NOT DEFINED INPUT OR NOT DEFINED OUTPUT OR NOT DEFINED SYMBOL)
    message(FATAL_ERROR "embed_file.cmake requires -DINPUT=... -DOUTPUT=... -DSYMBOL=...")
endif()

file(READ "${INPUT}" _hex HEX)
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

set(_final "// Auto-generated from ${INPUT} by cmake/embed_file.cmake. Do not edit.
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
