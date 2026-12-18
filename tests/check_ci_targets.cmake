cmake_minimum_required(VERSION 4.0)

foreach(name IN ITEMS ci sanitizers)
    file(STRINGS "${SOURCE_DIR}/.github/workflows/${name}.yml" lines)
    set(${name} "")
    foreach(line IN LISTS lines)
        if(NOT line MATCHES "^[ \t]*#")
            string(APPEND ${name} "${line}\n")
        endif()
    endforeach()
endforeach()

foreach(required IN ITEMS
        [=[- os: ubuntu-latest
            preset: relwithdebinfo-linux-x86_64
            cxxflags: ""]=]
        [=[- os: ubuntu-latest
            preset: relwithdebinfo-linux-x86_64
            cxxflags: -march=x86-64]=]
        [=[if [ "${{ runner.os }}" = Linux ]; then
          c++ ${{ matrix.cxxflags }} -Q --help=target | grep -E '^[[:space:]]+-march=']=]
        [=[if: matrix.cxxflags == '-march=x86-64']=]
        [=[c++ ${{ matrix.cxxflags }} -Q --help=target | grep -E '^[[:space:]]+-mfma[[:space:]]+\[disabled\]']=]
        [=[cmake --preset ${{ matrix.preset }} -Werror=author -Werror=deprecated -DCMAKE_CXX_FLAGS="${{ matrix.cxxflags }}"]=]
        [=[cmake --build --preset ${{ matrix.preset }}]=]
        [=[ctest --preset ${{ matrix.preset }}]=])
    string(FIND "${ci}" "${required}" position)
    if(position EQUAL -1)
        message(FATAL_ERROR "CI workflow is missing ${required}")
    endif()
endforeach()

set(required [=[c++ -Q --help=target | grep -E '^[[:space:]]+-march=']=])
string(FIND "${sanitizers}" "${required}" position)
if(position EQUAL -1)
    message(FATAL_ERROR "sanitizer workflow is missing ${required}")
endif()
