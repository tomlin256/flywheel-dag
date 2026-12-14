# build_tools_warnings.cmake — the warning flags of a project's own targets.
#
# A project builds its own code with more of GCC's and Clang's warnings than they give by default, with a use of a [[deprecated]]
# API as an error, and, where its option says so, with every warning an error. This maps a compiler and the option's value to that
# list of compile options, in this order:
#
#   -Wall -Wextra -Wpedantic           warnings beyond the defaults, and those that strict ISO C and C++ demand.
#   -Werror=deprecated-declarations    a use of a [[deprecated]] API is an error, whatever the option.
#   -Werror                            last, where the option is true: every other warning is an error too.
#
# Exactly GNU, Clang and AppleClang get the list, each matched whole and in its case: CMake's ids for GCC, for Clang and for
# Apple's Clang. Clang is also the id of clang-cl, which takes MSVC's options and reads -Wall as -Weverything: build-tools does not
# support it. Another compiler may not take these flags, or may read them otherwise, so any other id gets an empty list until it is
# added here, and an id that only holds one of the three, as ARMClang and XLClang do, is another id. The option's value is read as
# if() reads a variable that holds it, which is how a project's own if(<option>) reads the option, so the list and the project agree
# on every value: the empty string, 0, NOTFOUND, a word that ends in -NOTFOUND, and OFF, NO, FALSE, N and IGNORE in any case are
# false, and anything else is true, ON, YES, TRUE, Y and every other number among them.
#
# A project gives the list to the targets of its own directories, and to no dependency that it fetches, with
# build_tools_add_target_options(IN <directory>... COMPILE <option>...) (build_tools_target_options.cmake), once its last target is
# made and after its sanitizer's options (build_tools_sanitizers.cmake): two calls of that function add up in call order, so a
# unit then has the sanitizer's options first and -Werror last. A dependency's warnings are not the project's to answer, and
# -Werror on its code would fail the project's build on a warning that the project cannot fix. A project does this at the top
# level only, and declares its option there: one that another project fetches leaves the warnings of the build to that one.
#
# Including this file runs build_tools_copy.cmake, which stops the configure where this copy of build-tools has no VERSION, or where
# another copy was included first and its build_tools_warnings.cmake is not, byte for byte, this one; then it defines the function
# below and does nothing else. build-tools' test_warnings (its tests/check_warnings.cmake) holds it.
#
# build_tools_get_warning_flags(<out> <compiler-id> <as-errors>)
#
#   Sets <out>, in the caller's scope, to the list for the compiler whose CMake id is <compiler-id>: for GNU, Clang and AppleClang
#   the four flags above, in their order, and -Werror after them when <as-errors> is true; for any other id an empty list. It sets
#   no other variable, so a cmake -P script calls it as a configure does. <as-errors> is the value of the project's option, not its
#   name: a name is a word, which is true, so build_tools_get_warning_flags(flags GNU MY_WARNINGS_AS_ERRORS) gives -Werror with the
#   option off.
#
#   A call with more or fewer than three arguments, an empty <out> and an empty <compiler-id> each stop with a FATAL_ERROR that
#   names the call's form. CMake leaves CMAKE_CXX_COMPILER_ID empty before project() enables CXX, so a project calls this after
#   project(). It leaves it empty too for a compiler that it cannot identify ("The CXX compiler identification is unknown"):
#   build-tools supports no such compiler and has no flags for one, so the call stops the configure, and the project chooses what to
#   do with it. Pass the id and <as-errors> quoted, so that an empty one is still an argument. In a project's root CMakeLists.txt,
#   after project(), with its copy of build-tools in cmake/shared:
#
#     if(PROJECT_IS_TOP_LEVEL)
#         include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/shared/modules/build_tools_warnings.cmake)
#         option(MY_WARNINGS_AS_ERRORS "Make every compiler warning an error in this project's own targets" ON)
#         build_tools_get_warning_flags(warning_flags "${CMAKE_CXX_COMPILER_ID}" "${MY_WARNINGS_AS_ERRORS}")
#     endif()
#     add_subdirectory(src)
#     add_subdirectory(tests)
#     if(PROJECT_IS_TOP_LEVEL AND warning_flags)
#         include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/shared/modules/build_tools_target_options.cmake)
#         build_tools_add_target_options(IN src tests COMPILE ${warning_flags})
#     endif()

include("${CMAKE_CURRENT_LIST_DIR}/build_tools_copy.cmake")

# The function names no parameter, so that a call with too few arguments meets the refusal below, which names the call's form, and
# not CMake's own, which names only the function.
function(build_tools_get_warning_flags)
    set(call "build_tools_get_warning_flags(<out> <compiler-id> <as-errors>)")
    if(ARGC GREATER 3)
        # Each argument after the third as it was given: ARGN would split one that holds a semicolon.
        set(words "")
        math(EXPR last "${ARGC} - 1")
        foreach(i RANGE 3 ${last})
            string(APPEND words " '${ARGV${i}}'")
        endforeach()
        string(STRIP "${words}" words)
        message(FATAL_ERROR "build_tools_get_warning_flags: unknown argument ${words}; the call is ${call}")
    endif()
    if(ARGC LESS 3)
        message(FATAL_ERROR "build_tools_get_warning_flags: takes three arguments, and was given ${ARGC}; the call is ${call}, "
                            "with the id and <as-errors> quoted, so that an empty one is an argument")
    endif()
    set(out "${ARGV0}")
    set(compiler_id "${ARGV1}")
    set(as_errors "${ARGV2}")
    if("${out}" STREQUAL "")
        message(FATAL_ERROR "build_tools_get_warning_flags: <out> is empty; it names the variable that gets the list: ${call}")
    endif()
    if("${compiler_id}" STREQUAL "")
        message(FATAL_ERROR "build_tools_get_warning_flags: <compiler-id> is empty. CMake leaves CMAKE_CXX_COMPILER_ID empty "
                            "before project() enables CXX: call this after project(). It leaves it empty too for a compiler "
                            "that it cannot identify (\"The CXX compiler identification is unknown\"): build-tools supports no "
                            "such compiler and has no flags for one, so the configure stops here and the project chooses what to "
                            "do with it. The call is ${call}")
    endif()

    set(flags "")
    set(ids GNU Clang AppleClang)
    if(compiler_id IN_LIST ids)
        set(flags -Wall -Wextra -Wpedantic -Werror=deprecated-declarations)
        # The variable, not its value, is the condition: if() then reads the value as it reads a project's option.
        if(as_errors)
            list(APPEND flags -Werror)
        endif()
    endif()
    set(${out} "${flags}" PARENT_SCOPE)
endfunction()
