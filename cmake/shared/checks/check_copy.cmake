# check_copy.cmake — a project's copy of build-tools is as it was written: every file that its MANIFEST lists is there with its
# SHA-256, and no other file is.
#
# Run by the project's ctest as
#
#   cmake -DCOPY_DIR=<dir> -P <dir>/checks/check_copy.cmake
#
# It needs no network. MANIFEST is "build-tools <tag> <commit>", then "<sha256>  <path>" for each file, as build-tools' tools/vendor.cmake
# writes them. It fails on a missing or malformed MANIFEST; on an "untagged" one, a copy made from a branch to try a change, which is not
# to be committed; on a listed file that is missing, is a symbolic link or has another SHA-256; and on a file that the MANIFEST does not
# list, .DS_Store excepted. It reports every difference by its path. That the MANIFEST itself is the tag's is what check_copy_tag.cmake,
# beside it, holds against the tag.
#
# COPY_DIR is a parameter so that a hand-made change can be made to a scratch copy and must fail here.

cmake_minimum_required(VERSION 4.0)

if("${COPY_DIR}" STREQUAL "")
    message(FATAL_ERROR "COPY_DIR is not set\nusage: cmake -DCOPY_DIR=<dir> -P check_copy.cmake")
endif()
get_filename_component(copy "${COPY_DIR}" ABSOLUTE)
set(manifest "${copy}/MANIFEST")
if(NOT EXISTS "${manifest}")
    message(FATAL_ERROR "check_copy: ${copy} has no MANIFEST, so it is no copy of build-tools: write one with tools/vendor.cmake")
endif()

# ── the manifest ─────────────────────────────────────────────────────────────
file(READ "${manifest}" text)
# The characters that a CMake list gives meaning to, so that a line can be an item of one.
string(REPLACE ";" "<semicolon>" text "${text}")
string(REPLACE "[" "<lbracket>" text "${text}")
string(REPLACE "]" "<rbracket>" text "${text}")
string(REGEX REPLACE "\n$" "" text "${text}")
string(REPLACE "\n" ";" lines "${text}")
list(POP_FRONT lines header)
set(malformed "check_copy: ${manifest} is malformed")
if(NOT header MATCHES "^build-tools (v[0-9]+\\.[0-9]+\\.[0-9]+|untagged) ([0-9a-f]+)$")
    message(FATAL_ERROR "${malformed}: its first line is '${header}', not 'build-tools <tag> <commit>'")
endif()
set(tag "${CMAKE_MATCH_1}")
set(commit "${CMAKE_MATCH_2}")
string(LENGTH "${commit}" length)
if(NOT length EQUAL 40)
    message(FATAL_ERROR "${malformed}: '${commit}' is not a commit")
endif()

set(listed "")
set(problems "")
set(number 1)
foreach(line IN LISTS lines)
    math(EXPR number "${number} + 1")
    set(hash "")
    set(path "")
    if(line MATCHES "^([0-9a-f]+)  (.+)$")
        set(hash "${CMAKE_MATCH_1}")
        set(path "${CMAKE_MATCH_2}")
    endif()
    string(LENGTH "${hash}" length)
    if(NOT length EQUAL 64 OR path STREQUAL "MANIFEST" OR path MATCHES "(^/|(^|/)\\.\\.(/|$))" OR path IN_LIST listed)
        message(FATAL_ERROR "${malformed}: line ${number} is '${line}', not '<sha256>  <path>' for a file of the copy listed once")
    endif()
    list(APPEND listed "${path}")

    set(file "${copy}/${path}")
    if(IS_SYMLINK "${file}")
        string(APPEND problems "\n  ${path}: is a symbolic link")
    elseif(NOT EXISTS "${file}")
        string(APPEND problems "\n  ${path}: missing")
    elseif(IS_DIRECTORY "${file}")
        string(APPEND problems "\n  ${path}: is a directory")
    else()
        file(SHA256 "${file}" actual)
        if(NOT actual STREQUAL hash)
            string(APPEND problems "\n  ${path}: differs from its SHA-256 in the MANIFEST")
        endif()
    endif()
endforeach()
list(LENGTH listed count)
if(count EQUAL 0)
    message(FATAL_ERROR "${malformed}: it lists no file")
endif()

# ── what the manifest does not list ──────────────────────────────────────────
file(GLOB_RECURSE present RELATIVE "${copy}" "${copy}/*")
foreach(path IN LISTS present)
    get_filename_component(name "${path}" NAME)
    if(path STREQUAL "MANIFEST" OR name STREQUAL ".DS_Store" OR path IN_LIST listed)
        continue()
    endif()
    string(APPEND problems "\n  ${path}: not in the MANIFEST")
endforeach()

if(tag STREQUAL "untagged")
    string(APPEND problems "\n  MANIFEST: untagged, a copy of the commit ${commit} made to try it: copy a tag before committing")
endif()

if(NOT problems STREQUAL "")
    message(FATAL_ERROR "check_copy: ${copy} is not a copy of build-tools ${tag} as it was written:${problems}\n"
                        "The copy is never edited in place: change build-tools, release it, and copy the release with its "
                        "tools/vendor.cmake.")
endif()
message(STATUS "check_copy: ${copy} is build-tools ${tag} (${commit}), ${count} files")
