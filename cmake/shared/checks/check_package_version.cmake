# check_package_version.cmake — a package's version file answers find_package as SameMajorVersion does: it accepts a request for its
# own major version, at or below its own version, and refuses every other.
#
# Run by a project's ctest as
#
#   cmake -DVERSION_FILE=<file> -DPROJECT_VERSION=<version> [-DREFUSED=<request>;...] -P check_package_version.cmake
#
# VERSION_FILE is the <Package>ConfigVersion.cmake that a project writes with write_basic_package_version_file and installs beside its
# package config, and PROJECT_VERSION, major.minor.patch, is the project's version. A consumer's find_package asks the file, once for
# each request, whether the request is compatible. Under SameMajorVersion a consumer that asks for another major release, or for a
# newer version than is installed, is refused rather than handed a package that does not keep that release's promises. This asks the
# file each request of a table derived from PROJECT_VERSION (major M, minor N, patch P):
#
#   accepted   M   M.0   M.N   M.N.P   M.N.0   and, when N > 0, M.(N-1)
#   refused    M.(N+1)   M.N.(P+1)   M+1   M+1.0   and, when M > 0, M-1
#
# and each request of REFUSED, which must be refused too, whatever the version: the requests of consumers of an earlier series, such as
# a project's releases before 1.0.0. A request is major[.minor[.patch]]. At a version M.0.P a SameMinorVersion file answers each of
# these requests as a SameMajorVersion file does, so only a version whose minor is not 0 tells the two apart. The report names every
# request that the file answers wrongly. A missing or empty VERSION_FILE or PROJECT_VERSION, a PROJECT_VERSION that is not
# major.minor.patch, a VERSION_FILE that is not a file and a REFUSED entry that is not a request are refused before the file is asked,
# all of them in one report.
#
# Each request is asked as find_package asks it: PACKAGE_FIND_VERSION is the request, PACKAGE_FIND_VERSION_MAJOR, _MINOR and _PATCH
# are its numbers, 0 for one that it leaves out (a request for 1 has minor 0 and patch 0), and PACKAGE_FIND_VERSION_RANGE is empty,
# which is all that CMake's own version files read of a request that is not a range. A file written without ARCH_INDEPENDENT also
# compares the consumer's CMAKE_SIZEOF_VOID_P with the package's, but only when the consumer has one, which a script does not, so a
# file is read the same way with and without it.
#
# VERSION_FILE is a parameter so that a hand-made change can be made to a scratch copy of a project and must fail here.

cmake_minimum_required(VERSION 4.0)

set(usage "usage: cmake -DVERSION_FILE=<file> -DPROJECT_VERSION=<version> [-DREFUSED=<request>;...] -P check_package_version.cmake")
set(request_regex "^([0-9]+)(\\.([0-9]+))?(\\.([0-9]+))?$")

# ── the parameters ───────────────────────────────────────────────────────────
set(problems "")
foreach(var IN ITEMS VERSION_FILE PROJECT_VERSION)
    if("${${var}}" STREQUAL "")
        string(APPEND problems "  ${var} is not set\n")
    endif()
endforeach()
if(NOT "${VERSION_FILE}" STREQUAL "" AND (NOT EXISTS "${VERSION_FILE}" OR IS_DIRECTORY "${VERSION_FILE}"))
    string(APPEND problems "  VERSION_FILE ${VERSION_FILE} is not a file\n")
endif()
if(NOT "${PROJECT_VERSION}" STREQUAL "" AND NOT PROJECT_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
    string(APPEND problems "  PROJECT_VERSION '${PROJECT_VERSION}' is not major.minor.patch\n")
endif()
set(also_refused "")
foreach(request IN LISTS REFUSED)
    if(request STREQUAL "")
        continue()
    endif()
    if(request MATCHES "${request_regex}")
        list(APPEND also_refused "${request}")
    else()
        string(APPEND problems "  REFUSED names '${request}', which is not a request major[.minor[.patch]]\n")
    endif()
endforeach()
if(NOT problems STREQUAL "")
    message(FATAL_ERROR "check_package_version.cmake cannot ask the version file:\n${problems}${usage}")
endif()

# ── the requests ─────────────────────────────────────────────────────────────
string(REGEX MATCH "^([0-9]+)\\.([0-9]+)\\.([0-9]+)$" version "${PROJECT_VERSION}")
set(M ${CMAKE_MATCH_1})
set(N ${CMAKE_MATCH_2})
set(P ${CMAKE_MATCH_3})
math(EXPR M_next "${M} + 1")
math(EXPR N_next "${N} + 1")
math(EXPR P_next "${P} + 1")

set(accepted "${M}" "${M}.0" "${M}.${N}" "${M}.${N}.${P}" "${M}.${N}.0")
if(N GREATER 0)
    math(EXPR N_prev "${N} - 1")
    list(APPEND accepted "${M}.${N_prev}")
endif()
set(refused "${M}.${N_next}" "${M}.${N}.${P_next}" "${M_next}" "${M_next}.0")
if(M GREATER 0)
    math(EXPR M_prev "${M} - 1")
    list(APPEND refused "${M_prev}")
endif()
list(APPEND refused ${also_refused})
list(REMOVE_DUPLICATES accepted)
list(REMOVE_DUPLICATES refused)

# compatible(<request> <out>): <out> is TRUE when the version file, asked as find_package asks it, accepts <request>.
function(compatible request out)
    # The numbers come from one match of the whole request. string(REGEX REPLACE "^...") would restart the match at the end of each
    # replacement, so a "^" would strip every leading number, not the first.
    string(REGEX MATCH "${request_regex}" matched "${request}")
    set(PACKAGE_FIND_VERSION "${request}")
    set(PACKAGE_FIND_VERSION_MAJOR "${CMAKE_MATCH_1}")
    set(PACKAGE_FIND_VERSION_MINOR 0)
    set(PACKAGE_FIND_VERSION_PATCH 0)
    if(NOT "${CMAKE_MATCH_3}" STREQUAL "")
        set(PACKAGE_FIND_VERSION_MINOR "${CMAKE_MATCH_3}")
    endif()
    if(NOT "${CMAKE_MATCH_5}" STREQUAL "")
        set(PACKAGE_FIND_VERSION_PATCH "${CMAKE_MATCH_5}")
    endif()
    unset(PACKAGE_FIND_VERSION_RANGE)
    unset(PACKAGE_VERSION_COMPATIBLE)
    include("${VERSION_FILE}")
    if(PACKAGE_VERSION_COMPATIBLE)
        set(${out} TRUE PARENT_SCOPE)
    else()
        set(${out} FALSE PARENT_SCOPE)
    endif()
endfunction()

# ── the answers ──────────────────────────────────────────────────────────────
foreach(request IN LISTS accepted)
    compatible("${request}" ok)
    if(NOT ok)
        string(APPEND problems "  a request for ${request} is refused, and should be accepted\n")
    endif()
endforeach()
foreach(request IN LISTS refused)
    compatible("${request}" ok)
    if(ok)
        string(APPEND problems "  a request for ${request} is accepted, and should be refused\n")
    endif()
endforeach()

if(NOT problems STREQUAL "")
    message(FATAL_ERROR "${VERSION_FILE} does not answer find_package as a SameMajorVersion file for version ${PROJECT_VERSION} "
                        "does:\n"
                        "${problems}"
                        "A project writes it with write_basic_package_version_file(<file> VERSION ${PROJECT_VERSION} COMPATIBILITY "
                        "SameMajorVersion), and names in REFUSED only requests that such a file refuses.")
endif()
string(JOIN ", " accepted_text ${accepted})
string(JOIN ", " refused_text ${refused})
message(STATUS "package version ${PROJECT_VERSION}: ${VERSION_FILE} accepts ${accepted_text} and refuses ${refused_text}, as "
               "SameMajorVersion does")
