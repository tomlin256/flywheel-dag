# build_tools_platform.cmake — which platform a build tree is for, and the guard that refuses a tree whose name or record says
# another.
#
# A CMake build tree belongs to one OS and one architecture: it records the absolute path of its source, the compiler, the target
# and the flags. A checkout that is built on a Mac and in a Linux container that mounts it needs a tree for each, and a tree named
# for one platform but configured on another is a label that lies, found out later by a link error or by a test that dies with
# "Exec format error". So a tree is named <kind>-<os>-<arch> and kept under build/: build/release-macos-arm64,
# build/asan-linux-arm64. The kind is one lower-case word, a letter and then letters and digits: a CMake build type, a sanitizer
# mode, or whatever a hand-made tree wants. The OS is macos or linux, and the architecture arm64 or x86_64. A tree's name is the
# last component of its path.
#
# A project's root CMakeLists.txt calls build_tools_guard_tree before project() and at the top level only: a refused tree is then
# left with no compiler detected, and a consumer's tree is the consumer's. Including this file runs build_tools_copy.cmake, which
# stops the configure where this copy of build-tools has no VERSION, or where another copy was included first and its
# build_tools_platform.cmake is not, byte for byte, this one; then it defines the functions below and does nothing else. Each of
# them works before project(). build-tools' test_platform (its tests/check_platform.cmake) holds them.
#
# build_tools_get_platform(<out> <system-name> <machine>)
#
#   Sets <out> to the platform of a host, <os>-<arch>. The system name Darwin, as CMake spells it, is macos, and any other is
#   lower-cased as it stands (Linux is linux). The machine is lower-cased, with aarch64 spelled arm64 and amd64 spelled x86_64, so
#   a Mac and a Linux container on the same chip both say arm64; any other machine is lower-cased as it stands. An empty system
#   name or machine is refused, and so is an argument after the machine.
#
# build_tools_check_tree_name(<out> <name> <platform> <recorded> [SANITIZE <mode> SANITIZE_OPTION <option>])
#
#   Sets <out> to empty, or to the text of the first problem with a tree called <name> on a host of <platform>. <recorded> is the
#   platform that the tree recorded on its first configure, or empty. <mode> is the sanitizer mode that the tree is configured
#   for, "" or OFF for none, and <option> is the name of the project's option that holds it, for the text: the two go together,
#   and a project that has no sanitizer mode passes neither. The rules, in the order they are checked:
#
#     1. A name has the shape of a platform tree when it is an optional kind, then macos or linux, then a dash or the end of the
#        name (release-linux-arm64, linux-x86_64, debug-macos). It must then be [<kind>-]<platform>, followed by the end of the
#        name or by a dash after which anything is free (release-linux-arm64-gcc13), so a truthful name for a variant passes;
#        release-linux-arm64x and debug-macos-arm64.old are refused. Any other name (build, scratch, cmake-build-debug,
#        release-linuxbrew, release-windows-x86_64) claims no platform and is not examined; a kind is a letter and then letters
#        and digits, so 2025-macos-arm64, rel_dbg-linux-x86_64 and cmake-build-linux-x86_64 are among them. Names are compared
#        in lower case, because a Mac's filesystem is case-insensitive, and so is a Mac folder that a container mounts. The text
#        names the platform that the name claims, the OS after its kind and then what follows the OS's dash up to the next dash
#        (macos-arm64.old), and the name of the tree's own kind for this host.
#     2. A platform tree for this host whose kind is asan or tsan must be configured for that mode, compared exactly, as the
#        option compares it: a tree named for a sanitizer that is not on runs its tests uninstrumented, and they pass for
#        nothing. Without SANITIZE_OPTION the project has no sanitizer mode, and such a name is refused. Nothing else is required
#        of a sanitizer tree: release-linux-arm64 may be configured for one, and a name that claims no platform (asan-scratch) is
#        not examined.
#     3. A tree that recorded another platform than <platform> is refused, whatever its name. That covers a name that claims
#        nothing, and two hosts that see the checkout at the same path, which CMake's own check of the source path cannot tell
#        apart.
#
#   An empty <platform> is refused.
#
# build_tools_guard_tree(RECORD <cache-entry> [SANITIZE <mode> SANITIZE_OPTION <option>])
#
#   The root's guard. It reads the host's platform from CMAKE_HOST_SYSTEM_NAME and cmake_host_system_information(QUERY
#   OS_PLATFORM), since CMAKE_HOST_SYSTEM_PROCESSOR is empty until project(), and the tree's name from CMAKE_BINARY_DIR, and
#   stops the configure with the text of a problem as a FATAL_ERROR. A tree that passes records the platform in <cache-entry>, an
#   INTERNAL entry that the project names, so that its trees keep the record they hold; the record is read from that cache entry,
#   whatever a variable of its name holds. The mode is read before the project declares its option, so it is what the command
#   line, a preset or an earlier configure put in the cache, or nothing: pass it quoted, so that an empty one is still a value,
#   the same as OFF. A call without RECORD is refused.
#
# The two that take SANITIZE refuse an argument that they do not know, a keyword with no value, SANITIZE or SANITIZE_OPTION
# without the other, and an empty SANITIZE_OPTION, naming the call's form. In a project's root CMakeLists.txt, with its copy of
# build-tools in cmake/shared:
#
#     if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
#         include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/shared/modules/build_tools_platform.cmake)
#         build_tools_guard_tree(RECORD MY_TREE_PLATFORM SANITIZE "${MY_SANITIZE}" SANITIZE_OPTION MY_SANITIZE)
#     endif()
#     project(my LANGUAGES CXX)

include("${CMAKE_CURRENT_LIST_DIR}/build_tools_copy.cmake")

# _build_tools_check_arguments(<caller> <call>)
#
# Refuses what a call of <caller>, build_tools_check_tree_name or build_tools_guard_tree, gave that the function cannot use: an
# argument that it does not know, a keyword with no value, SANITIZE or SANITIZE_OPTION without the other, and an empty
# SANITIZE_OPTION. It reads the arg_ variables that the caller's cmake_parse_arguments set or removed, SANITIZE and SANITIZE_OPTION
# among its keywords, so that no variable of an outer scope is taken for one of them. <call> is the caller's form, for the message.
function(_build_tools_check_arguments caller call)
    # An empty argument that is no keyword's value is unparsed too: the variable is then defined, and empty.
    if(DEFINED arg_UNPARSED_ARGUMENTS)
        string(REPLACE ";" "' '" words "${arg_UNPARSED_ARGUMENTS}")
        message(FATAL_ERROR "${caller}: unknown argument '${words}'; the call is ${call}")
    endif()
    if(DEFINED arg_KEYWORDS_MISSING_VALUES)
        list(GET arg_KEYWORDS_MISSING_VALUES 0 keyword)
        # An empty mode, unquoted, is no argument, and leaves SANITIZE with no value: its refusal says to quote the mode.
        set(hint "")
        if(keyword STREQUAL "SANITIZE")
            set(hint ", with the mode quoted, so that an empty one is a value")
        endif()
        message(FATAL_ERROR "${caller}: ${keyword} has no value; the call is ${call}${hint}")
    endif()
    if(DEFINED arg_SANITIZE AND NOT DEFINED arg_SANITIZE_OPTION)
        message(FATAL_ERROR "${caller}: SANITIZE needs SANITIZE_OPTION <option>, the name of the project's option that holds "
                            "the mode, so that a refusal can name it: ${call}")
    endif()
    if(DEFINED arg_SANITIZE_OPTION AND NOT DEFINED arg_SANITIZE)
        message(FATAL_ERROR "${caller}: SANITIZE_OPTION needs SANITIZE <mode>, the mode that the option holds, quoted, so that "
                            "an empty one is a value: ${call}")
    endif()
    if(DEFINED arg_SANITIZE_OPTION AND "${arg_SANITIZE_OPTION}" STREQUAL "")
        message(FATAL_ERROR "${caller}: SANITIZE_OPTION has an empty name; it names the project's option that holds the mode: "
                            "${call}")
    endif()
endfunction()

function(build_tools_get_platform out system_name machine)
    set(call "build_tools_get_platform(<out> <system-name> <machine>)")
    if(ARGC GREATER 3)
        string(REPLACE ";" "' '" words "${ARGN}")
        message(FATAL_ERROR "build_tools_get_platform: unknown argument '${words}'; the call is ${call}")
    endif()
    if("${system_name}" STREQUAL "")
        message(FATAL_ERROR "build_tools_get_platform: the system name is empty; pass CMAKE_HOST_SYSTEM_NAME, or another CMake "
                            "system name: ${call}")
    endif()
    if("${machine}" STREQUAL "")
        message(FATAL_ERROR "build_tools_get_platform: the machine is empty; pass what cmake_host_system_information(QUERY "
                            "OS_PLATFORM) gives: ${call}")
    endif()

    if("${system_name}" STREQUAL "Darwin")
        set(os macos)
    else()
        string(TOLOWER "${system_name}" os)
    endif()
    string(TOLOWER "${machine}" arch)
    if(arch STREQUAL "aarch64")
        set(arch arm64)
    elseif(arch STREQUAL "amd64")
        set(arch x86_64)
    endif()
    set(${out} "${os}-${arch}" PARENT_SCOPE)
endfunction()

function(build_tools_check_tree_name out name platform recorded)
    set(call "build_tools_check_tree_name(<out> <name> <platform> <recorded> [SANITIZE <mode> SANITIZE_OPTION <option>])")
    cmake_parse_arguments(PARSE_ARGV 4 arg "" "SANITIZE;SANITIZE_OPTION" "")
    _build_tools_check_arguments(build_tools_check_tree_name "${call}")
    if("${platform}" STREQUAL "")
        message(FATAL_ERROR "build_tools_check_tree_name: the platform is empty; pass the host's, as build_tools_get_platform "
                            "spells it: ${call}")
    endif()

    set(problem "")
    set(advice "A build tree belongs to one OS and one architecture: use")
    set(presets "under build/ (cmake --list-presets shows the presets for this host).")
    string(TOLOWER "${name}" lower)

    # Rule 1: a name with the shape of a platform tree claims a platform, and it must be this host's.
    if(lower MATCHES "^([a-z][a-z0-9]*-)?(macos|linux)(-|$)")
        if(NOT lower MATCHES "^([a-z][a-z0-9]*-)?${platform}(-|$)")
            # The platform that the name claims: the OS after its kind, and what follows the OS's dash up to the next dash, if
            # anything does.
            string(REGEX MATCH "^([a-z][a-z0-9]*-)?(macos|linux)(-([^-]+))?" ignored "${lower}")
            set(kind "${CMAKE_MATCH_1}")
            set(claimed "${CMAKE_MATCH_2}")
            if(NOT "${CMAKE_MATCH_4}" STREQUAL "")
                string(APPEND claimed "-${CMAKE_MATCH_4}")
            endif()
            string(CONCAT problem "the build directory \"${name}\" is for ${claimed}, but this host is ${platform}. ${advice} "
                                  "\"${kind}${platform}\" ${presets}")
        elseif(lower MATCHES "^(asan|tsan)-")
            # Rule 2: a platform tree for this host whose kind is a sanitizer is configured for that sanitizer.
            set(mode "${CMAKE_MATCH_1}")
            string(CONCAT must "A tree named for a sanitizer must be configured for it, or its tests run uninstrumented and pass "
                               "for nothing:")
            if(NOT DEFINED arg_SANITIZE_OPTION)
                string(CONCAT problem "the build directory \"${name}\" is named for the ${mode} sanitizer, but this project has no "
                                      "sanitizer mode (no SANITIZE_OPTION is given). ${must} name the tree for what it is.")
            elseif(NOT "${arg_SANITIZE}" STREQUAL "${mode}")
                set(shown "${arg_SANITIZE}")
                if("${shown}" STREQUAL "")
                    set(shown OFF)
                endif()
                string(CONCAT problem "the build directory \"${name}\" is named for the ${mode} sanitizer, but "
                                      "${arg_SANITIZE_OPTION} is '${shown}'. ${must} use -D${arg_SANITIZE_OPTION}=${mode}, or "
                                      "name the tree for what it is.")
            endif()
        endif()
    endif()

    # Rule 3: a tree remembers the platform of its first configure, whatever it is called.
    if("${problem}" STREQUAL "" AND NOT "${recorded}" STREQUAL "" AND NOT "${recorded}" STREQUAL "${platform}")
        string(CONCAT problem "the build directory \"${name}\" was first configured on ${recorded}, but this host is "
                              "${platform}. ${advice} \"<kind>-${platform}\" ${presets}")
    endif()

    set(${out} "${problem}" PARENT_SCOPE)
endfunction()

function(build_tools_guard_tree)
    set(call "build_tools_guard_tree(RECORD <cache-entry> [SANITIZE <mode> SANITIZE_OPTION <option>])")
    cmake_parse_arguments(PARSE_ARGV 0 arg "" "RECORD;SANITIZE;SANITIZE_OPTION" "")
    _build_tools_check_arguments(build_tools_guard_tree "${call}")
    if("${arg_RECORD}" STREQUAL "")
        message(FATAL_ERROR "build_tools_guard_tree: needs RECORD <cache-entry>, the cache entry in which a tree records the "
                            "platform of its first configure: ${call}")
    endif()

    cmake_host_system_information(RESULT machine QUERY OS_PLATFORM)
    build_tools_get_platform(platform "${CMAKE_HOST_SYSTEM_NAME}" "${machine}")
    cmake_path(GET CMAKE_BINARY_DIR FILENAME name)
    # The record is the cache entry, whatever a variable of its name holds.
    set(recorded "$CACHE{${arg_RECORD}}")
    if(DEFINED arg_SANITIZE_OPTION)
        build_tools_check_tree_name(problem "${name}" "${platform}" "${recorded}"
                                    SANITIZE "${arg_SANITIZE}" SANITIZE_OPTION "${arg_SANITIZE_OPTION}")
    else()
        build_tools_check_tree_name(problem "${name}" "${platform}" "${recorded}")
    endif()
    if(NOT "${problem}" STREQUAL "")
        message(FATAL_ERROR "${problem}")
    endif()

    # The tree passed, so the entry holds this platform, or nothing on a first configure. An entry that holds nothing goes before
    # it is written: one that -D<cache-entry>= made has no type, and set() would give it one and keep its empty value.
    if("${recorded}" STREQUAL "")
        unset(${arg_RECORD} CACHE)
    endif()
    set(${arg_RECORD} "${platform}" CACHE INTERNAL "The platform this build tree was first configured on")
endfunction()
