# build_tools_sanitizers.cmake — the compile and link options of a sanitizer mode.
#
# A project offers a sanitizer as one option whose value is a mode, and this maps the mode to the options that switch it on:
#
#   "" or OFF   no sanitizer, and no option.
#   asan        AddressSanitizer and UndefinedBehaviorSanitizer.
#   tsan        ThreadSanitizer.
#
# Modes, not free-form flags: AddressSanitizer and ThreadSanitizer cannot share a binary, and a value that names no mode stops the
# configure, since a mistyped adress that meant no sanitizer would give a tree that passes because it sanitised nothing. A mode is
# matched exactly, in its case, for the same reason. The function sets the caller's two variables and nothing else, so a cmake -P
# script calls it as a configure does. build-tools' test_sanitizer_flags (its tests/check_sanitizer_flags.cmake) holds it.
#
# -fno-omit-frame-pointer keeps the stacks of a report readable. No option sets an optimisation or a debug level: the build type is
# the project's, and one with line information, as RelWithDebInfo, gives a report its lines. -fno-sanitize-recover=undefined is for
# asan alone: UndefinedBehaviorSanitizer reports and carries on by default, which leaves a test run green over a real finding, and
# with the option its first report aborts the process. AddressSanitizer aborts on its own, and ThreadSanitizer exits non-zero once it
# has reported, so neither needs it.
#
# A project gives the lists to every target of its tree, the dependencies that it fetches included, with
# build_tools_add_target_options (build_tools_target_options.cmake) once its last target is made. ThreadSanitizer needs that: it sees
# only the synchronisation that it intercepts or instruments, so a lock-free handshake inside code built without it reads as a race.
#
# build_tools_get_sanitizer_flags(<compile-out> <link-out> <mode> OPTION_NAME <name>)
#
#   Sets <compile-out> and <link-out>, in the caller's scope, to the lists of compile and link options of <mode>, each in the order
#   that the compiler is given them, and both to empty lists for "" and OFF. Any other mode stops with a FATAL_ERROR:
#
#     <name>='<mode>' is not a sanitizer mode. Use one of: OFF, asan, tsan.
#
#   <name> is the project's option that holds the mode, for that message. OPTION_NAME and a name are required, whatever the mode, and
#   an argument that the function does not know is an error. Pass the mode quoted, so that an empty one is still an argument. In a
#   project's root CMakeLists.txt, with its copy of build-tools in cmake/shared:
#
#     include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/shared/modules/build_tools_sanitizers.cmake)
#     include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/shared/modules/build_tools_target_options.cmake)
#     set(MY_SANITIZE OFF CACHE STRING "Sanitizer: OFF, asan or tsan")
#     set_property(CACHE MY_SANITIZE PROPERTY STRINGS OFF asan tsan)
#     build_tools_get_sanitizer_flags(sanitize_compile sanitize_link "${MY_SANITIZE}" OPTION_NAME MY_SANITIZE)
#     if(sanitize_compile)
#         build_tools_add_target_options(COMPILE ${sanitize_compile} LINK ${sanitize_link})
#     endif()

include("${CMAKE_CURRENT_LIST_DIR}/build_tools_copy.cmake")

function(build_tools_get_sanitizer_flags compile_out link_out mode)
    set(call "build_tools_get_sanitizer_flags(<compile-out> <link-out> <mode> OPTION_NAME <name>)")
    cmake_parse_arguments(PARSE_ARGV 3 arg "" "OPTION_NAME" "")
    # An empty argument that is no keyword's value is unparsed too: the variable is then defined, and empty.
    if(DEFINED arg_UNPARSED_ARGUMENTS)
        string(REPLACE ";" "' '" words "${arg_UNPARSED_ARGUMENTS}")
        message(FATAL_ERROR "build_tools_get_sanitizer_flags: unknown argument '${words}'; the call is ${call}, with the mode "
                            "quoted, so that an empty one is an argument")
    endif()
    if("${arg_OPTION_NAME}" STREQUAL "")
        message(FATAL_ERROR "build_tools_get_sanitizer_flags: needs OPTION_NAME <name>, the name of the project's option that holds "
                            "the mode, so that the refusal of a mode can name it: ${call}")
    endif()

    if("${mode}" STREQUAL "" OR "${mode}" STREQUAL "OFF")
        set(compile "")
        set(link "")
    elseif("${mode}" STREQUAL "asan")
        set(compile -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
        set(link -fsanitize=address,undefined)
    elseif("${mode}" STREQUAL "tsan")
        set(compile -fsanitize=thread -fno-omit-frame-pointer)
        set(link -fsanitize=thread)
    else()
        message(FATAL_ERROR "${arg_OPTION_NAME}='${mode}' is not a sanitizer mode. Use one of: OFF, asan, tsan.")
    endif()
    set(${compile_out} "${compile}" PARENT_SCOPE)
    set(${link_out} "${link}" PARENT_SCOPE)
endfunction()
