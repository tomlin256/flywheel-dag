# build_tools_copy.cmake — one copy of build-tools in a configure.
#
# Every module of build-tools includes this file before anything else. CMake's function names are global: a second copy of build-tools
# included in one configure would replace the first's functions for every caller after it, and say nothing. So the first copy that a
# configure includes records its directory and version, in the global properties BUILD_TOOLS_COPY_DIR and BUILD_TOOLS_COPY_VERSION, and
# an include from another directory, of the same version or of another, stops the configure and names both. The rule that keeps a
# configure to one copy is that only the top-level project includes build-tools. The same copy included again is allowed, from any
# directory, as is the same copy under another path that is a link to it.
#
# test_one_copy (tests/check_one_copy.cmake) holds it.

file(REAL_PATH "${CMAKE_CURRENT_LIST_DIR}/.." _build_tools_this_dir)
if(NOT EXISTS "${_build_tools_this_dir}/VERSION")
    message(FATAL_ERROR "build-tools: ${_build_tools_this_dir} has no VERSION, so it is no copy of build-tools: write it with "
                        "tools/vendor.cmake of build-tools")
endif()
file(STRINGS "${_build_tools_this_dir}/VERSION" _build_tools_this_version LIMIT_COUNT 1)

get_property(_build_tools_first_dir GLOBAL PROPERTY BUILD_TOOLS_COPY_DIR)
if("${_build_tools_first_dir}" STREQUAL "")
    set_property(GLOBAL PROPERTY BUILD_TOOLS_COPY_DIR "${_build_tools_this_dir}")
    set_property(GLOBAL PROPERTY BUILD_TOOLS_COPY_VERSION "${_build_tools_this_version}")
elseif(NOT _build_tools_first_dir STREQUAL _build_tools_this_dir)
    get_property(_build_tools_first_version GLOBAL PROPERTY BUILD_TOOLS_COPY_VERSION)
    message(FATAL_ERROR
        "build-tools: two copies of build-tools in one configure:\n"
        "  ${_build_tools_first_dir} (version ${_build_tools_first_version}), included first\n"
        "  ${_build_tools_this_dir} (version ${_build_tools_this_version}), included now\n"
        "A function's name is global, so the second would replace the first's functions without a word. Only the top-level project "
        "includes build-tools: a project that may be fetched or added by another includes it only where it is the top-level project.")
endif()

unset(_build_tools_this_dir)
unset(_build_tools_this_version)
unset(_build_tools_first_dir)
