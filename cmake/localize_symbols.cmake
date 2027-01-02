#
# Copyright(c) 2026 Alliance for Open Media
#
# This source code is subject to the terms of the BSD 3-Clause Clear License and
# the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear License
# was not distributed with this source code in the LICENSE file, you can
# obtain it at https://www.aomedia.org/license. If the Alliance for Open
# Media Patent License 1.0 was not distributed with this source code in the
# PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
#

# Script mode helper (cmake -P) that hides every global symbol of a static
# library except the ones starting with KEEP_PREFIX.
#
# Static archives ignore -fvisibility=hidden, so the internal symbols SVT-AV2
# inherited from SVT-AV1 clash when both libraries are linked into the same
# binary. The archive is prelinked into a single relocatable object (running
# LTO code generation at that point if requested), all symbols that do not
# start with KEEP_PREFIX are made local, and the archive is rebuilt from that
# object.
#
# MODE=prefix is for COFF (MinGW), where lld has no ld -r and objcopy cannot
# localize symbols: every defined global symbol that does not start with
# KEEP_PREFIX is renamed to PREFIX<name> in all members of the archive,
# definitions and references alike. This includes the .refptr.<name> COMDAT
# stubs, which the linker would otherwise merge with the ones of another
# library.
#
# Required variables: LIB, C_COMPILER, NM, OBJCOPY, AR, KEEP_PREFIX
# Optional variables: LTO (GNU only), C_FLAGS (used for LTO code generation),
#                     MODE (localize, the default, or prefix), PREFIX (prefix mode)
#
# KEEP_PREFIX is a plain string, not a regex: nested cmd.exe /C calls on
# Windows drop a ^ from the command line.

foreach(var LIB C_COMPILER NM OBJCOPY AR KEEP_PREFIX)
    if(NOT DEFINED ${var} OR "${${var}}" STREQUAL "")
        message(FATAL_ERROR "localize_symbols: ${var} is not set")
    endif()
endforeach()
set(keep_regex "^${KEEP_PREFIX}")

if(MODE STREQUAL "prefix")
    if(NOT DEFINED PREFIX OR PREFIX STREQUAL "" OR PREFIX MATCHES "${keep_regex}")
        message(FATAL_ERROR "localize_symbols: PREFIX must be set and must not start with ${KEEP_PREFIX}")
    endif()
    execute_process(
        COMMAND "${NM}" -g --defined-only --format=posix "${LIB}"
        OUTPUT_VARIABLE symbols
        RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "localize_symbols: ${NM} failed on ${LIB}")
    endif()
    string(REPLACE "\n" ";" symbols "${symbols}")
    set(renamed "")
    set(kept 0)
    foreach(line IN LISTS symbols)
        # "<name> <type> ...", skip the "<archive>[<member>]:" headers
        if(NOT line MATCHES "^([^ ]+) [A-Za-z] ")
            continue()
        endif()
        set(name "${CMAKE_MATCH_1}")
        if(name MATCHES "${keep_regex}")
            math(EXPR kept "${kept} + 1")
        else()
            list(APPEND renamed "${name}")
        endif()
    endforeach()
    if(kept EQUAL 0)
        message(FATAL_ERROR "localize_symbols: no symbol of ${LIB} starts with ${KEEP_PREFIX}")
    endif()
    list(REMOVE_DUPLICATES renamed)
    set(map "")
    foreach(name IN LISTS renamed)
        string(APPEND map "${name} ${PREFIX}${name}\n")
    endforeach()
    set(map_file "${LIB}.redefine.txt")
    file(WRITE "${map_file}" "${map}")
    execute_process(
        COMMAND "${OBJCOPY}" --redefine-syms=${map_file} "${LIB}" "${LIB}.renamed"
        RESULT_VARIABLE result
        ERROR_VARIABLE error)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "localize_symbols: ${OBJCOPY} failed:\n${error}")
    endif()
    file(RENAME "${LIB}.renamed" "${LIB}")
    file(REMOVE "${map_file}")
    execute_process(
        COMMAND "${AR}" s "${LIB}"
        RESULT_VARIABLE result
        ERROR_VARIABLE error)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "localize_symbols: ${AR} s failed:\n${error}")
    endif()
    return()
elseif(DEFINED MODE AND NOT MODE STREQUAL "" AND NOT MODE STREQUAL "localize")
    message(FATAL_ERROR "localize_symbols: unknown MODE ${MODE}")
endif()

set(work_dir "${LIB}.localize")
file(REMOVE_RECURSE "${work_dir}")
file(MAKE_DIRECTORY "${work_dir}")

separate_arguments(c_flags UNIX_COMMAND "${C_FLAGS}")
set(partial_link_flags -r -nostdlib -nostartfiles)
if(LTO)
    list(APPEND partial_link_flags ${c_flags} -flto=auto -flinker-output=nolto-rel)
endif()

execute_process(
    COMMAND "${C_COMPILER}" ${partial_link_flags} -o "${work_dir}/prelinked.o"
            -Wl,--whole-archive "${LIB}" -Wl,--no-whole-archive
    RESULT_VARIABLE result
    ERROR_VARIABLE error)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "localize_symbols: partial link of ${LIB} failed:\n${error}")
endif()

execute_process(
    COMMAND "${NM}" -g --defined-only --format=posix "${work_dir}/prelinked.o"
    OUTPUT_VARIABLE symbols
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "localize_symbols: ${NM} failed on ${work_dir}/prelinked.o")
endif()

string(REPLACE "\n" ";" symbols "${symbols}")
set(keep "")
foreach(line IN LISTS symbols)
    string(REGEX MATCH "^[^ ]+" name "${line}")
    if(name MATCHES "${keep_regex}")
        string(APPEND keep "${name}\n")
    endif()
endforeach()
if(keep STREQUAL "")
    message(FATAL_ERROR "localize_symbols: no symbol of ${LIB} starts with ${KEEP_PREFIX}")
endif()
file(WRITE "${work_dir}/keep.txt" "${keep}")

execute_process(
    COMMAND "${OBJCOPY}" --keep-global-symbols=${work_dir}/keep.txt "${work_dir}/prelinked.o" "${work_dir}/localized.o"
    RESULT_VARIABLE result
    ERROR_VARIABLE error)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "localize_symbols: ${OBJCOPY} failed:\n${error}")
endif()

file(REMOVE "${LIB}")
execute_process(
    COMMAND "${AR}" rcs "${LIB}" "${work_dir}/localized.o"
    RESULT_VARIABLE result
    ERROR_VARIABLE error)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "localize_symbols: ${AR} failed:\n${error}")
endif()

file(REMOVE_RECURSE "${work_dir}")
