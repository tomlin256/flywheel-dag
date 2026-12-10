# build_tools_copy.cmake — one version of each module of build-tools in a configure.
#
# Every module of build-tools includes this file before anything else. CMake's function names are global: a module of a second copy of
# build-tools included in one configure would replace the first's functions for every caller after it, and say nothing. So the first
# copy that a configure includes records its directory and version, in the global properties BUILD_TOOLS_COPY_DIR and
# BUILD_TOOLS_COPY_VERSION, and a module of a copy in another directory is taken only if it is, byte for byte, the first copy's module
# of the same name: what it defines again is then what is already defined. Anything else, of the same version or of another, stops the
# configure and names both copies. So a project includes build-tools where it is the top-level project, and below the top level only
# where it has something to give its own targets there. The same copy included again is allowed, from any directory, as is the same
# copy under another path that is a link to it.
#
# This file runs in the version of the copy that includes it, which need not be the first copy's. So it defines no function or macro,
# and the two properties keep their names and meaning from release to release.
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
    # Another copy: why its include is refused, or nothing where the including file is a module of this copy that is the first's.
    set(_build_tools_refusal "this include of the second is by no module of it")
    get_filename_component(_build_tools_module "${CMAKE_PARENT_LIST_FILE}" NAME)
    get_filename_component(_build_tools_module_dir "${CMAKE_PARENT_LIST_FILE}" DIRECTORY)
    file(REAL_PATH "${_build_tools_module_dir}" _build_tools_module_dir)
    file(REAL_PATH "${_build_tools_this_dir}/modules" _build_tools_own_dir)
    if(_build_tools_module_dir STREQUAL _build_tools_own_dir)
        set(_build_tools_refusal "the first has no modules/${_build_tools_module}")
        if(EXISTS "${_build_tools_first_dir}/modules/${_build_tools_module}")
            file(SHA256 "${_build_tools_first_dir}/modules/${_build_tools_module}" _build_tools_first_hash)
            file(SHA256 "${CMAKE_PARENT_LIST_FILE}" _build_tools_this_hash)
            set(_build_tools_refusal "their modules/${_build_tools_module} differ")
            if(_build_tools_first_hash STREQUAL _build_tools_this_hash)
                set(_build_tools_refusal "")
            endif()
        endif()
    endif()
    if(NOT _build_tools_refusal STREQUAL "")
        get_property(_build_tools_first_version GLOBAL PROPERTY BUILD_TOOLS_COPY_VERSION)
        message(FATAL_ERROR
            "build-tools: two copies of build-tools in one configure, and ${_build_tools_refusal}:\n"
            "  ${_build_tools_first_dir} (version ${_build_tools_first_version}), included first\n"
            "  ${_build_tools_this_dir} (version ${_build_tools_this_version}), included now\n"
            "A function's name is global, so the second would replace the first's functions without a word. A second copy's module is "
            "taken only where it is byte for byte the first's: give the projects of this configure releases of build-tools whose "
            "modules agree, or include build-tools only where a project is the top-level one.")
    endif()
endif()

unset(_build_tools_this_dir)
unset(_build_tools_this_version)
unset(_build_tools_first_dir)
unset(_build_tools_first_version)
unset(_build_tools_first_hash)
unset(_build_tools_this_hash)
unset(_build_tools_module)
unset(_build_tools_module_dir)
unset(_build_tools_own_dir)
unset(_build_tools_refusal)
