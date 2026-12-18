cmake_minimum_required(VERSION 4.0)
file(STRINGS "${SOURCE_DIR}/.github/workflows/clang-tidy.yml" lines)
set(workflow "")
foreach(line IN LISTS lines)
    if(NOT line MATCHES "^[ \t]*#")
        string(APPEND workflow "${line}\n")
    endif()
endforeach()
foreach(required IN ITEMS
        [=["clang-tools-$LLVM_MAJOR"]=]
        [=[INCLUDE_CLEANER=clang-include-cleaner-$LLVM_MAJOR]=]
        [=[INCLUDE_CLEANER=$(brew --prefix llvm)/bin/clang-include-cleaner]=]
        [=[-DFLYWHEEL_DAG_INCLUDE_CLEANER="$INCLUDE_CLEANER"]=]
        [=[-R '^clang_tidy_']=])
    string(FIND "${workflow}" "${required}" position)
    if(position EQUAL -1)
        message(FATAL_ERROR "clang-tidy workflow is missing ${required}")
    endif()
endforeach()
