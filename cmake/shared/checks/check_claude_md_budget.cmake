# check_claude_md_budget.cmake — the files that Claude Code loads from a checkout stay within the sizes that the project gives.
#
# Run by a project's ctest as
#
#   cmake -DSOURCE_DIR=<dir> -DROOT_BYTES=<n> -DFILE_CHARS=<n> [-DIMPORTS=<path>;... -DIMPORT_BYTES=<n>]
#         -P check_claude_md_budget.cmake
#
# Claude Code loads the CLAUDE.md at the top of a checkout whole into every session, with the files that it imports, so every
# byte of them is paid in every session, and a file that nothing holds to a size grows by a paragraph at a time. A CLAUDE.md in a
# directory below loads when Claude first reads a file there, and past 40000 characters only the start of one is kept. So it holds:
#
#   ROOT_BYTES     the CLAUDE.md at the top of SOURCE_DIR is at most this many bytes;
#   FILE_CHARS     every CLAUDE.md of the checkout, the top one included, is at most this many characters;
#   IMPORT_BYTES   each file of IMPORTS, a path relative to SOURCE_DIR, is at most this many bytes.
#
# A budget is in bytes, which is what the context pays and what `wc -c` prints. The cap is in characters, which is what Claude Code
# counts and what `wc -m` prints in a UTF-8 locale: an em dash is one character and three bytes. A character is a byte that is not a
# continuation byte of UTF-8 (0x80 to 0xBF). Each limit is a count of at least one, and IMPORTS and IMPORT_BYTES come together or not
# at all. A missing CLAUDE.md at the top, and a file of IMPORTS that is missing or is a directory, are refused: a check that found
# nothing to measure would hold nothing. Every file over its limit, and every one missing, is named in one run.
#
# It finds each CLAUDE.md by its name in any case, as Claude Code on macOS loads a claude.md as CLAUDE.md, so that a checkout gets
# one verdict on every system: one at the top, in any case, is the top one. It looks below SOURCE_DIR, but not in the directories
# where a checkout holds what is not its own: a build tree (build*/ and cmake-build-*/), .git/, and .claude/ and .cache/, which hold
# copies of a checkout, at the top, and node_modules/ at any depth; a file at the top is no such directory, whatever its name. It
# names no file of the checkout by its path, so that a check of the paths that a workflow ignores, which takes a path that a check
# script writes after SOURCE_DIR for a file that the script reads, does not count CLAUDE.md as read: whether a change to CLAUDE.md
# alone must start the suite is the project's to say. The files of IMPORTS reach it as a parameter for the same reason.
#
# SOURCE_DIR is a parameter so that a hand-made change can be made to a scratch copy of a project and must fail here.

cmake_minimum_required(VERSION 4.0)

string(CONCAT usage "usage: cmake -DSOURCE_DIR=<dir> -DROOT_BYTES=<n> -DFILE_CHARS=<n> [-DIMPORTS=<path>;... -DIMPORT_BYTES=<n>] "
                    "-P check_claude_md_budget.cmake")
if("${SOURCE_DIR}" STREQUAL "")
    message(FATAL_ERROR "SOURCE_DIR is not set\n${usage}")
endif()
get_filename_component(source "${SOURCE_DIR}" ABSOLUTE)
if(NOT IS_DIRECTORY "${source}")
    message(FATAL_ERROR "SOURCE_DIR is '${SOURCE_DIR}', which is not a directory\n${usage}")
endif()
foreach(limit IN ITEMS ROOT_BYTES FILE_CHARS)
    if("${${limit}}" STREQUAL "")
        message(FATAL_ERROR "${limit} is not set\n${usage}")
    elseif(NOT "${${limit}}" MATCHES "^[1-9][0-9]*$")
        message(FATAL_ERROR "${limit} is '${${limit}}', not a count of at least one\n${usage}")
    endif()
endforeach()

set(imports "")
foreach(import IN LISTS IMPORTS)
    if(NOT import STREQUAL "")
        list(APPEND imports "${import}")
    endif()
endforeach()
list(REMOVE_DUPLICATES imports)
list(LENGTH imports import_count)
if(import_count GREATER 0 AND "${IMPORT_BYTES}" STREQUAL "")
    message(FATAL_ERROR "IMPORTS names files and IMPORT_BYTES is not set: give the two together\n${usage}")
endif()
if(import_count EQUAL 0 AND NOT "${IMPORT_BYTES}" STREQUAL "")
    message(FATAL_ERROR "IMPORT_BYTES is set and IMPORTS names no file: give the two together\n${usage}")
endif()
if(import_count GREATER 0 AND NOT "${IMPORT_BYTES}" MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "IMPORT_BYTES is '${IMPORT_BYTES}', not a count of at least one\n${usage}")
endif()

# measure(<file> <bytes> <characters>): the size of a UTF-8 file in bytes and in characters. string(LENGTH) counts bytes, so the
# file is read as hex, two digits a byte, and its characters are its bytes less those whose first digit is 8, 9, a or b.
function(measure file bytes_out characters_out)
    file(READ "${file}" hex HEX)
    string(LENGTH "${hex}" hex_length)
    math(EXPR bytes "${hex_length} / 2")
    string(REGEX MATCHALL "[0-9a-f][0-9a-f]" each_byte "${hex}")
    list(FILTER each_byte INCLUDE REGEX "^[89ab]")
    list(LENGTH each_byte continuation)
    math(EXPR characters "${bytes} - ${continuation}")
    set(${bytes_out} "${bytes}" PARENT_SCOPE)
    set(${characters_out} "${characters}" PARENT_SCOPE)
endfunction()

# ── every CLAUDE.md of the checkout ──────────────────────────────────────────
# Every file is listed, and a CLAUDE.md is told by its name in lower case: a glob of CMake's ignores case on macOS, not on Linux.
file(GLOB top RELATIVE "${source}" "${source}/*")
set(files "")
foreach(entry IN LISTS top)
    if(NOT IS_DIRECTORY "${source}/${entry}")
        set(found "${entry}")
    elseif(entry MATCHES "^(build.*|cmake-build-.*|\\.git|\\.claude|\\.cache|node_modules)$")
        continue()
    else()
        file(GLOB_RECURSE found RELATIVE "${source}" "${source}/${entry}/*")
    endif()
    foreach(path IN LISTS found)
        string(TOLOWER "${path}" name)
        if(name MATCHES "(^|/)claude\\.md$" AND NOT path MATCHES "(^|/)node_modules/")
            list(APPEND files "${path}")
        endif()
    endforeach()
endforeach()
list(SORT files)
set(top_files "${files}")
list(FILTER top_files EXCLUDE REGEX "/")

set(problems "")
set(report "")
if("${top_files}" STREQUAL "")
    string(APPEND problems "  no CLAUDE.md at the top, which every session loads: a check that found nothing to measure would hold "
                           "nothing\n")
endif()
foreach(path IN LISTS files)
    measure("${source}/${path}" bytes characters)
    string(APPEND report "  ${path}: ${bytes} bytes, ${characters} characters\n")
    if(path IN_LIST top_files AND bytes GREATER ROOT_BYTES)
        string(APPEND problems "  ${path} is ${bytes} bytes, over the ${ROOT_BYTES} that ROOT_BYTES allows\n")
    endif()
    if(characters GREATER FILE_CHARS)
        string(APPEND problems "  ${path} is ${characters} characters, over the ${FILE_CHARS} that FILE_CHARS allows\n")
    endif()
endforeach()

# ── the files that it imports ────────────────────────────────────────────────
foreach(import IN LISTS imports)
    if(NOT EXISTS "${source}/${import}")
        string(APPEND problems "  ${import} is missing, and IMPORTS names it\n")
    elseif(IS_DIRECTORY "${source}/${import}")
        string(APPEND problems "  ${import} is a directory, and IMPORTS names files\n")
    else()
        file(SIZE "${source}/${import}" bytes)
        string(APPEND report "  ${import}: ${bytes} bytes, an import\n")
        if(bytes GREATER IMPORT_BYTES)
            string(APPEND problems "  ${import} is ${bytes} bytes, over the ${IMPORT_BYTES} that IMPORT_BYTES allows\n")
        endif()
    endif()
endforeach()

if(NOT problems STREQUAL "")
    message(FATAL_ERROR "the files that Claude Code loads from ${source} are over their budget:\n${problems}"
                        "Keep rules, commands and traps; move a runbook into a document that is read when it is needed, and point at "
                        "what a header, a CMake comment or a check script already says rather than saying it again.")
endif()
set(import_budget "")
if(import_count GREATER 0)
    set(import_budget ", an import ${IMPORT_BYTES} bytes")
endif()
string(REGEX REPLACE "\n$" "" report "${report}")
message(STATUS "the files that Claude Code loads from ${source} are within their budget (the top CLAUDE.md ${ROOT_BYTES} bytes, "
               "any CLAUDE.md ${FILE_CHARS} characters${import_budget}):\n${report}")
