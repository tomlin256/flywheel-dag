# check_sanitizer_canary.cmake — a sanitizer tree's canary stops, with the sanitizer's own report in its output.
#
# Run by a project's ctest as
#
#   cmake -DCANARY=<program> -DEXPECT=<regex> -P check_sanitizer_canary.cmake
#
# A canary is a program of a sanitizer tree that commits one deliberate violation and returns 0 itself, so the exit status and the
# report both come from the sanitizer. This runs CANARY and requires BOTH:
#
#   - a non-zero exit. UBSan only gets one from -fno-sanitize-recover=undefined; without it the report is printed and the process
#     exits 0, which is a green run over a real finding.
#   - the sanitizer's own report header (EXPECT) in the output. A non-zero exit alone could be any crash, and says nothing about the
#     sanitizer.
#
# Either one missing fails the check, and the refusal says which and shows the canary's output. That is what proves a sanitizer
# tree's options are live: with every real test green, a tree whose options never reached the compiler is only visible here. The
# output is what the canary writes to standard output and to standard error, read as one; EXPECT is a regular expression that must
# match a part of it; and an end by a signal is a stop, as an exit with any status but 0 is.
#
# CANARY and EXPECT must be set and not empty. CANARY must be the full path of a file that exists and is not a directory, so
# that a canary that cannot be started, as one whose tree is not built yet, is refused as such, and not reported as a canary that
# died of something other than the sanitizer. EXPECT must not match an empty output: a sanitizer's report is never
# empty, and an expression that matches an empty output, as an empty expression does, would pass a canary that dies of any crash and
# prints nothing. A refusal of either names it and the usage, and the canary is not run.
#
# CANARY is a parameter so that a stand-in, a script that prints and exits as a canary that fails would, can be run in a canary's
# place and must fail here.

cmake_minimum_required(VERSION 4.0)

set(usage "usage: cmake -DCANARY=<program> -DEXPECT=<regex> -P check_sanitizer_canary.cmake")
set(problems "")
if(NOT DEFINED CANARY)
    string(APPEND problems "CANARY is not set\n")
elseif("${CANARY}" STREQUAL "")
    string(APPEND problems "CANARY is empty, and names no program to run\n")
elseif(NOT IS_ABSOLUTE "${CANARY}")
    string(APPEND problems "CANARY is '${CANARY}', which is not a full path\n")
elseif(NOT EXISTS "${CANARY}")
    string(APPEND problems "CANARY is '${CANARY}', which does not exist: build the tree first\n")
elseif(IS_DIRECTORY "${CANARY}")
    string(APPEND problems "CANARY is '${CANARY}', which is a directory, not a program\n")
endif()
if(NOT DEFINED EXPECT)
    string(APPEND problems "EXPECT is not set\n")
elseif("${EXPECT}" STREQUAL "")
    string(APPEND problems "EXPECT is empty, and an empty regular expression matches any output\n")
elseif("" MATCHES "${EXPECT}")
    string(APPEND problems "EXPECT is '${EXPECT}', which matches an empty output, so that a canary that stops and prints no report "
                           "would pass\n")
endif()
if(NOT problems STREQUAL "")
    message(FATAL_ERROR "${problems}${usage}")
endif()

# One variable for both streams: the sanitizers report on stderr, and merging keeps the report in order with whatever else the
# program printed.
execute_process(
    COMMAND "${CANARY}"
    RESULT_VARIABLE status
    OUTPUT_VARIABLE output
    ERROR_VARIABLE output)

if("${output}" MATCHES "${EXPECT}")
    set(reported TRUE)
else()
    set(reported FALSE)
endif()

# status is "0" for a clean exit, a number for another exit code, and text such as "Subprocess aborted" when a signal ended the
# process: anything but "0" is a stop.
if("${status}" STREQUAL "0")
    if(reported)
        message(FATAL_ERROR
            "${CANARY} printed the sanitizer's report and exited 0: the sanitizer is live but does not stop on a finding, so a "
            "real one would leave a green run. UBSan needs -fno-sanitize-recover=undefined.\n${output}")
    endif()
    message(FATAL_ERROR
        "${CANARY} exited 0 with no report: the sanitizer caught nothing. Its options probably never reached the compiler or the "
        "linker, or a runtime option switched it off (ASAN_OPTIONS=detect_leaks=0 does, for a leak canary).\n${output}")
endif()
if(NOT reported)
    message(FATAL_ERROR
        "${CANARY} stopped (${status}) but its output has no match for '${EXPECT}': it died of something other than the "
        "sanitizer.\n${output}")
endif()
message(STATUS "${CANARY} stopped (${status}) with a report matching '${EXPECT}'")
