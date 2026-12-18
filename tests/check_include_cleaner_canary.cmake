# Exercise both main-file modes and the pair's shared direct includes.
cmake_minimum_required(VERSION 4.0)
foreach(var IN ITEMS TOOL MAJOR SCRIPT WORK_DIR)
    if(NOT ${var})
        message(FATAL_ERROR "${var} is required")
    endif()
endforeach()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}/include/flywheel")
set(header "${WORK_DIR}/include/flywheel/sample.hpp")
set(inline "${WORK_DIR}/include/flywheel/sample.inl")

function(run expect)
    execute_process(COMMAND "${CMAKE_COMMAND}" -DTOOL=${TOOL} -DMAJOR=${MAJOR}
                    -DINCLUDE_DIR=${WORK_DIR}/include -DDEPENDENCY_INCLUDE_DIRS=${WORK_DIR}/include
                    -DWORK_DIR=${WORK_DIR}/scratch -P "${SCRIPT}"
                    RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(expect STREQUAL "pass")
        if(NOT result STREQUAL "0")
            message(FATAL_ERROR "cleaner rejected the canary:\n${out}${err}")
        endif()
    elseif(result STREQUAL "0" OR NOT "${out}${err}" MATCHES "${expect}")
        message(FATAL_ERROR "cleaner did not report ${expect}:\n${out}${err}")
    endif()
endfunction()

file(WRITE "${header}" "#pragma once\n#include <typeindex>\nconst std::type_info& value();\n#include \"sample.inl\"\n")
file(WRITE "${inline}" "#pragma once\ninline const std::type_info& value() { return typeid(int); }\n")
run("sample.hpp needs <typeinfo>")

file(WRITE "${header}" "#pragma once\n#include <typeindex>\n#include <typeinfo>\nconst std::type_info& value();\n#include \"sample.inl\"\n")
run(pass)

file(WRITE "${header}" "#pragma once\n#include <typeindex>\nint value();\n#include \"sample.inl\"\n")
file(WRITE "${inline}" "#pragma once\ninline int value() { throw std::bad_cast(); }\n")
run("sample.inl needs <typeinfo>")

file(WRITE "${inline}" "#pragma once\n#include <typeinfo>\ninline int value() { throw std::bad_cast(); }\n")
run(pass)
