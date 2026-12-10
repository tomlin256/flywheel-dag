# check_ci_paths.cmake — the paths that a project's workflows ignore are files that no run of theirs reads.
#
# Run by a project's ctest as
#
#   cmake -DSOURCE_DIR=<dir> -DCHECK_DIRS=<dir>;... [-DREADS=<path>;...] [-DINPUTS=<path>;...] [-DLINT_TESTS=<regex>]
#         [-DSAME_LISTS=ON] -P check_ci_paths.cmake
#
# A workflow does not run for a push or a pull request whose changed paths all match its paths-ignore list. That is right for a
# file that the run does not read, and silently wrong for any other: an ignored file that a build or a check reads can break in a
# change that no run looked at. So this holds the lists to the checkout. It reads every workflow, a file directly in .github/workflows
# whose name ends in .yml or .yaml, and in each that a push or a pull request starts:
#
#   - a paths-ignore list under one of its push and pull_request triggers has one under the other too, and the two are the same;
#   - each entry is a file name or <dir>/** and nothing else: the check does not guess what another pattern matches;
#   - each entry matches a file of the checkout: a misspelt entry ignores nothing;
#   - no entry covers a build input: a CMakeLists.txt, CMakePresets.json, *.cmake, *.cmake.in, *.cpp, *.hpp or *.inl file, the
#     .clang-tidy at the top, a file under .github/ (a workflow that ignored its own file would not run for a change to it), or a
#     file of INPUTS;
#   - no entry covers a file that a check reads, unless the workflow runs only the lint (LINT_TESTS). The checks read each file
#     that a script (*.cmake) below a directory of CHECK_DIRS names as ${SOURCE_DIR}/<name>, and each file of READS, which is
#     for what a check reads through a parameter or a glob, where no search for a name can see it. A name that ends in / is a
#     directory, and is not taken for a file that a check reads: READS can name a directory, and then every file below it.
#
# A workflow may have no list. One with neither trigger starts for nothing that a push or a pull request changes, so it has
# nothing to ignore: it is skipped. The status line names both kinds. The check fails when it finds no workflow, none with either
# trigger, none with a list, or no file that a check reads, so that a moved key or directory cannot pass by reading nothing.
#
# LINT_TESTS is the regular expression that selects the lint's tests, as ctest -R takes it. A line of a workflow holds one shell
# command, or several that &&, ||, |, & and ; join outside quotes, and each command that names ctest is a ctest command. A workflow
# each of whose ctest commands selects its tests with -R and exactly that expression, every -R of the command, runs no check but
# the lint, so it may ignore files that a check reads. A workflow with no ctest command, or with one that selects tests otherwise,
# runs the checks: `ctest -R '^lint_' && ctest` runs them.
#
# SAME_LISTS=ON holds every list to every other, so that one change starts every workflow or none: each workflow that a push or a
# pull request starts has both triggers and a list under each, and every list is the same.
#
# It reads each workflow line by line and expects its layout: the triggers under a bare `on:`, at two spaces; a paths-ignore at
# four spaces under its trigger; and its entries below it, one to a line, at six spaces. A comment, on a line of its own or after
# a value, is not read. A workflow in another layout (`on: [push, pull_request]`, a quoted "on", a list on the line of its key, a
# key at another indentation, a key with no entry below it) makes it fail and say where, and is never skipped: a workflow that it
# cannot read is not one that needs no list. So does a paths filter under push or pull_request, which runs the workflow only for
# the files that it names, whatever else changed: this check holds ignore lists only.
#
# The checkout is every file below SOURCE_DIR, less those in the directories at its top that hold what is not its own: a build
# tree (build*/ and cmake-build-*/, which hold the dependencies' files), .git/, and .claude/, .cache/ and node_modules/, which hold
# copies of a checkout and other projects' files; a file at the top is the checkout's own, whatever its name. Paths are matched
# in exact case, as git and GitHub hold them, so that a checkout gets one verdict on every system: an entry names a file or a
# directory of the checkout in exact case, and a workflow is a file in .github/workflows, spelled so, though its extension, .yml
# or .yaml, is read in any case, so that no file that GitHub might run as a workflow goes unread.
#
# CHECK_DIRS, READS and INPUTS are lists of paths relative to SOURCE_DIR, without . or .. in them. A directory of CHECK_DIRS
# holds a script; an entry of READS or INPUTS is a file, or a directory with every file below it. An entry at which the checkout
# holds no such thing, as after a rename, or one written another way, is refused: it would protect nothing.
#
# SOURCE_DIR is a parameter so that a hand-made change can be made to a scratch copy of a project and must fail here.

cmake_minimum_required(VERSION 4.0)

string(CONCAT usage "usage: cmake -DSOURCE_DIR=<dir> -DCHECK_DIRS=<dir>;... [-DREADS=<path>;...] [-DINPUTS=<path>;...] "
                    "[-DLINT_TESTS=<regex>] [-DSAME_LISTS=ON] -P check_ci_paths.cmake")
if("${SOURCE_DIR}" STREQUAL "")
    message(FATAL_ERROR "SOURCE_DIR is not set\n${usage}")
endif()
if(NOT IS_DIRECTORY "${SOURCE_DIR}")
    message(FATAL_ERROR "SOURCE_DIR ${SOURCE_DIR} is not a directory\n${usage}")
endif()
# The files are named relative to it, which takes an absolute path.
cmake_path(ABSOLUTE_PATH SOURCE_DIR NORMALIZE)
string(REGEX REPLACE "(.)/+$" "\\1" SOURCE_DIR "${SOURCE_DIR}")
set(check_dirs "")
foreach(entry IN LISTS CHECK_DIRS)
    if(NOT entry STREQUAL "")
        list(APPEND check_dirs "${entry}")
    endif()
endforeach()
if("${check_dirs}" STREQUAL "")
    message(FATAL_ERROR "CHECK_DIRS is not set: it names the directories of the scripts whose reads this check holds\n${usage}")
endif()
set(same_lists FALSE)
if(NOT "${SAME_LISTS}" STREQUAL "")
    string(TOUPPER "${SAME_LISTS}" value)
    if(value MATCHES "^(ON|TRUE|YES|1)$")
        set(same_lists TRUE)
    elseif(NOT value MATCHES "^(OFF|FALSE|NO|0)$")
        message(FATAL_ERROR "SAME_LISTS is '${SAME_LISTS}', not ON or OFF\n${usage}")
    endif()
endif()

# A line of a workflow is an item of a CMake list here, so the characters that a list gives meaning to are written as text that it
# does not, and written back in a message.
function(encode text out)
    string(REPLACE "\\" "<backslash>" text "${text}")
    string(REPLACE ";" "<semicolon>" text "${text}")
    string(REPLACE "[" "<lbracket>" text "${text}")
    string(REPLACE "]" "<rbracket>" text "${text}")
    set(${out} "${text}" PARENT_SCOPE)
endfunction()
function(decode text out)
    string(REPLACE "<rbracket>" "]" text "${text}")
    string(REPLACE "<lbracket>" "[" text "${text}")
    string(REPLACE "<semicolon>" ";" text "${text}")
    string(REPLACE "<backslash>" "\\" text "${text}")
    set(${out} "${text}" PARENT_SCOPE)
endfunction()

# The names of some paths, as one text for a message: "ci.yml, lint.yml", or "none".
function(base_names paths out)
    set(names "")
    foreach(path IN LISTS paths)
        get_filename_component(base "${path}" NAME)
        list(APPEND names "${base}")
    endforeach()
    string(JOIN ", " text ${names})
    if(text STREQUAL "")
        set(text "none")
    endif()
    set(${out} "${text}" PARENT_SCOPE)
endfunction()

# ── the checkout ─────────────────────────────────────────────────────────────
file(GLOB top RELATIVE "${SOURCE_DIR}" "${SOURCE_DIR}/*")
set(all_files "")
foreach(entry IN LISTS top)
    if(NOT IS_DIRECTORY "${SOURCE_DIR}/${entry}")
        list(APPEND all_files "${entry}")
    elseif(NOT entry MATCHES "^(build.*|cmake-build-.*|\\.git|\\.claude|\\.cache|node_modules)$")
        file(GLOB_RECURSE found RELATIVE "${SOURCE_DIR}" "${SOURCE_DIR}/${entry}/*")
        list(APPEND all_files ${found})
    endif()
endforeach()
list(SORT all_files)

# files_at(<path> <directories only> <out>): the files of the checkout at <path>, a file itself or every file below a directory.
function(files_at path directories_only out)
    string(REGEX REPLACE "/+$" "" path "${path}")
    set(here "")
    if(NOT path STREQUAL "")
        foreach(file IN LISTS all_files)
            string(FIND "${file}" "${path}/" at)
            if(at EQUAL 0 OR (NOT directories_only AND file STREQUAL path))
                list(APPEND here "${file}")
            endif()
        endforeach()
    endif()
    set(${out} "${here}" PARENT_SCOPE)
endfunction()

# ── the paths of the parameters ──────────────────────────────────────────────
set(parameter_problems "")
set(scripts "")
foreach(entry IN LISTS check_dirs)
    files_at("${entry}" TRUE below)
    list(FILTER below INCLUDE REGEX "\\.cmake$")
    if("${below}" STREQUAL "")
        string(APPEND parameter_problems "  CHECK_DIRS ${entry}: the checkout holds no script (*.cmake) below a directory of that "
                                         "name\n")
    endif()
    list(APPEND scripts ${below})
endforeach()
list(REMOVE_DUPLICATES scripts)
foreach(parameter IN ITEMS READS INPUTS)
    set(${parameter}_files "")
    foreach(entry IN LISTS ${parameter})
        if(entry STREQUAL "")
            continue()
        endif()
        files_at("${entry}" FALSE here)
        if("${here}" STREQUAL "")
            string(APPEND parameter_problems "  ${parameter} ${entry}: the checkout holds no file at that path, nor below it\n")
        endif()
        list(APPEND ${parameter}_files ${here})
    endforeach()
endforeach()
if(NOT parameter_problems STREQUAL "")
    message(FATAL_ERROR "paths given to this check name nothing that it can hold in ${SOURCE_DIR}. Each is relative to it, without "
                        ". or .. in it, and names a file or a directory of the checkout:\n${parameter_problems}${usage}")
endif()

# ── the files that the checks read ───────────────────────────────────────────
set(reads "")                               # "<name>|<script> reads", or "<name>|READS names"
foreach(script IN LISTS scripts)
    file(READ "${SOURCE_DIR}/${script}" text)
    string(REGEX MATCHALL "\\$\\{SOURCE_DIR\\}/[A-Za-z0-9_./-]+" references "${text}")
    foreach(reference IN LISTS references)
        string(REGEX REPLACE "^\\$\\{SOURCE_DIR\\}/" "" name "${reference}")
        if(NOT name MATCHES "/$")
            list(APPEND reads "${name}|${script} reads")
        endif()
    endforeach()
endforeach()
foreach(file IN LISTS READS_files)
    list(APPEND reads "${file}|READS names")
endforeach()
list(REMOVE_DUPLICATES reads)
set(read_names "")
foreach(read IN LISTS reads)
    string(REGEX REPLACE "\\|[^|]*$" "" name "${read}")
    list(APPEND read_names "${name}")
endforeach()
list(REMOVE_DUPLICATES read_names)
list(LENGTH read_names read_count)

# ── the lists in the workflows ───────────────────────────────────────────────
set(lint_text "")
if(NOT "${LINT_TESTS}" STREQUAL "")
    encode("${LINT_TESTS}" lint_text)
endif()

# commands(<line> <out>): the shell commands of an encoded line, as a list. A command ends at &&, ||, |, & or ; outside quotes, so
# that `ctest -R '^lint_' && ctest` is two commands, and `-R '^(lint_|format_)'` one argument.
function(commands line out)
    string(REGEX MATCHALL "'[^']*'|\"[^\"]*\"|&&|[|][|]|[|]|&|<semicolon>|[^'\"&|<]+|." tokens "${line}")
    set(found "")
    set(command "")
    foreach(token IN LISTS tokens)
        if(token MATCHES "^(&&|[|][|]|[|]|&|<semicolon>)$")
            list(APPEND found "${command}")
            set(command "")
        else()
            string(APPEND command "${token}")
        endif()
    endforeach()
    list(APPEND found "${command}")
    set(${out} "${found}" PARENT_SCOPE)
endfunction()

# selects_lint(<command> <out>): whether the ctest command selects its tests with -R and LINT_TESTS, every -R of it.
function(selects_lint command out)
    set(${out} FALSE PARENT_SCOPE)
    if(lint_text STREQUAL "")
        return()
    endif()
    string(REGEX MATCHALL "(^|[ \t])(-R|--tests-regex)[ \t]+('[^']*'|\"[^\"]*\"|[^ \t'\"]+)" selections "${command}")
    if("${selections}" STREQUAL "")
        return()
    endif()
    foreach(selection IN LISTS selections)
        string(REGEX REPLACE "^[ \t]*(-R|--tests-regex)[ \t]+" "" value "${selection}")
        string(REGEX REPLACE "^'(.*)'$" "\\1" value "${value}")
        string(REGEX REPLACE "^\"(.*)\"$" "\\1" value "${value}")
        if(NOT value STREQUAL lint_text)
            return()
        endif()
    endforeach()
    set(${out} TRUE PARENT_SCOPE)
endfunction()

# The workflows, from the files of the checkout, whose names are matched in exact case on every system.
set(workflow_files "${all_files}")
list(FILTER workflow_files INCLUDE REGEX "^\\.github/workflows/[^/]+\\.([Yy][Mm][Ll]|[Yy][Aa][Mm][Ll])$")

set(problems "")
set(unreadable 0)                           # the workflows, and the lists in them, that this check cannot read
set(filtered "")                            # the workflows with a push or a pull_request trigger, relative to the checkout
set(listed "")                              # those of them that have a list
set(unlisted "")                            # and those that have none
set(skipped "")                             # the workflows with neither trigger
set(n 0)                                    # a listed workflow's name, entries and kind are listed_name_<n>, listed_items_<n>
                                            # and listed_suite_<n>; an entry is "<line>|<entry>"
set(same_count 0)                           # with SAME_LISTS, the lists; the i-th is same_name_<i>, same_kind_<i>,
                                            # same_line_<i> and same_entries_<i>
foreach(name IN LISTS workflow_files)
    file(READ "${SOURCE_DIR}/${name}" yaml)
    string(REPLACE "\r" "" yaml "${yaml}")
    encode("${yaml}" yaml)
    # Each line starts with a bar, so that no line is an empty item and each keeps its number.
    string(REPLACE "\n" ";|" lines "|${yaml}")

    set(number 0)
    set(on_layout "")                       # "block": `on:` alone on its line; "inline": `on:` with its value after it
    set(on_line 0)
    set(in_on FALSE)
    set(trigger "")
    set(triggers "")
    set(collecting "")                      # the trigger whose list the lines below belong to
    set(layout "")                          # the report's lines for what this check cannot read in a list
    foreach(kind IN ITEMS push pull_request)
        set(ignore_${kind} "")              # "<line>|<entry>"
        set(key_${kind} 0)                  # the line of its paths-ignore key
        set(trigger_${kind} 0)              # the line of the trigger
    endforeach()
    set(ctest_commands 0)
    set(ctest_more 0)                       # the ctest commands that select more than the lint's tests
    foreach(item IN LISTS lines)
        math(EXPR number "${number} + 1")
        string(SUBSTRING "${item}" 1 -1 line)
        if(line MATCHES "^[ \t]*(#.*)?$")
            continue()                      # blank, or a comment
        endif()
        string(REGEX REPLACE "[ \t]+#.*$" "" code "${line}")          # less a comment after it
        if(code MATCHES "ctest")
            commands("${code}" line_commands)
            foreach(command IN LISTS line_commands)
                if(command MATCHES "ctest")
                    math(EXPR ctest_commands "${ctest_commands} + 1")
                    selects_lint("${command}" lint)
                    if(NOT lint)
                        math(EXPR ctest_more "${ctest_more} + 1")
                    endif()
                endif()
            endforeach()
        endif()
        if(NOT line MATCHES "^[ \t]")       # a top-level key ends the one before it
            set(in_on FALSE)
            set(trigger "")
            set(collecting "")
            if(line MATCHES "^on:[ \t]*(#.*)?$")
                set(in_on TRUE)
                set(on_layout "block")
                set(on_line ${number})
            elseif(line MATCHES "^on:")
                set(on_layout "inline")
                set(on_line ${number})
            endif()
            continue()
        endif()
        if(NOT in_on)
            continue()
        endif()
        set(paths_key FALSE)                # a paths or a paths-ignore key, in any layout
        if(code MATCHES "(^|[ \t{,])[\"']?paths(-ignore)?[\"']?[ \t]*:")
            set(paths_key TRUE)
        endif()
        if(line MATCHES "^  ([A-Za-z_]+):")  # a trigger: push, pull_request, ...
            set(trigger "${CMAKE_MATCH_1}")
            list(APPEND triggers "${trigger}")
            set(collecting "")
            if(trigger MATCHES "^(push|pull_request)$")
                set(trigger_${trigger} ${number})
                if(paths_key)
                    string(APPEND layout "  ${name}:${number}: a paths key on the line of the ${trigger} trigger, which this check "
                                         "cannot read: it reads a paths-ignore key on a line of its own below the trigger\n")
                endif()
            endif()
            continue()
        endif()
        if(NOT collecting STREQUAL "" AND line MATCHES "^      -[ \t]+(.*)$")
            set(entry "${CMAKE_MATCH_1}")
            string(REGEX REPLACE "[ \t]+#.*$" "" entry "${entry}")      # a comment after the entry
            string(STRIP "${entry}" entry)
            string(REGEX REPLACE "^'(.*)'$" "\\1" entry "${entry}")
            string(REGEX REPLACE "^\"(.*)\"$" "\\1" entry "${entry}")
            if(entry STREQUAL "")
                string(APPEND layout "  ${name}:${number}: an empty entry, which ignores nothing\n")
            else()
                list(APPEND ignore_${collecting} "${number}|${entry}")
            endif()
            continue()
        endif()
        set(collecting "")                  # any other line ends a list
        if(NOT trigger MATCHES "^(push|pull_request)$")
            continue()
        endif()
        if(code MATCHES "^    paths-ignore:[ \t]*$")
            set(collecting "${trigger}")
            set(key_${trigger} ${number})
        elseif(paths_key)
            if(NOT code MATCHES "paths-ignore")
                string(APPEND layout "  ${name}:${number}: a paths filter under ${trigger}, which runs the workflow only for the "
                                     "files that it names: this check holds paths-ignore lists only\n")
            elseif(code MATCHES "^    [\"']?paths-ignore")
                string(APPEND layout "  ${name}:${number}: a paths-ignore list on the line of its key, or a quoted key: this check "
                                     "reads a bare key and a block list below it, one entry to a line\n")
            else()
                string(APPEND layout "  ${name}:${number}: a paths-ignore key at another indentation: this check reads it at four "
                                     "spaces, under its trigger at two\n")
            endif()
        endif()
    endforeach()

    # A workflow that cannot be read in this layout is reported, and not skipped.
    if(on_layout STREQUAL "")
        string(APPEND problems "  ${name}: no top-level 'on:' key, which is the layout this check reads\n")
        math(EXPR unreadable "${unreadable} + 1")
        continue()
    elseif(on_layout STREQUAL "inline")
        string(APPEND problems "  ${name}:${on_line}: the triggers are on the line of 'on:'; this check reads the block layout, "
                               "with 'on:' alone and each trigger (push:, pull_request:) on a line of its own under it\n")
        math(EXPR unreadable "${unreadable} + 1")
        continue()
    elseif("${triggers}" STREQUAL "")
        string(APPEND problems "  ${name}:${on_line}: no trigger under 'on:' that this check can read (two-space indentation, "
                               "'  push:')\n")
        math(EXPR unreadable "${unreadable} + 1")
        continue()
    endif()

    if(NOT "push" IN_LIST triggers AND NOT "pull_request" IN_LIST triggers)
        list(APPEND skipped "${name}")
        continue()
    endif()
    list(APPEND filtered "${name}")

    if(NOT layout STREQUAL "")
        string(APPEND problems "${layout}")
        math(EXPR unreadable "${unreadable} + 1")
    endif()
    foreach(kind IN ITEMS push pull_request)
        set(entries_${kind} "")
        foreach(item IN LISTS ignore_${kind})
            string(REGEX REPLACE "^[0-9]+\\|" "" entry "${item}")
            list(APPEND entries_${kind} "${entry}")
        endforeach()
        list(SORT entries_${kind})
        if(key_${kind} GREATER 0 AND "${ignore_${kind}}" STREQUAL "")
            string(APPEND problems "  ${name}:${key_${kind}}: the paths-ignore of ${kind} has no entry that this check can read: "
                                   "it reads each on a line of its own, six spaces in, '      - <entry>'\n")
            math(EXPR unreadable "${unreadable} + 1")
        endif()
    endforeach()

    if("${ignore_push}" STREQUAL "" AND "${ignore_pull_request}" STREQUAL "")
        set(has_list FALSE)
    else()
        set(has_list TRUE)
    endif()
    if(same_lists)
        foreach(kind IN ITEMS push pull_request)
            if(NOT kind IN_LIST triggers)
                string(APPEND problems "  ${name}:${on_line}: no ${kind} trigger under 'on:'; with SAME_LISTS, a workflow that a "
                                       "push or a pull request starts has both, each with the same paths-ignore list\n")
            elseif("${entries_${kind}}" STREQUAL "")
                if(key_${kind} EQUAL 0)
                    string(APPEND problems "  ${name}:${trigger_${kind}}: found no paths-ignore list under the ${kind} trigger; "
                                           "with SAME_LISTS, every workflow that a push or a pull request starts has one under "
                                           "both\n")
                endif()
            else()
                math(EXPR same_count "${same_count} + 1")
                set(same_name_${same_count} "${name}")
                set(same_kind_${same_count} "${kind}")
                set(same_line_${same_count} "${key_${kind}}")
                set(same_entries_${same_count} "${entries_${kind}}")
            endif()
        endforeach()
    elseif(has_list)
        foreach(kind IN ITEMS push pull_request)
            if(kind IN_LIST triggers AND "${entries_${kind}}" STREQUAL "" AND key_${kind} EQUAL 0)
                string(APPEND problems "  ${name}:${trigger_${kind}}: found no paths-ignore list under the ${kind} trigger, which "
                                       "has one under the other\n")
            endif()
        endforeach()
        if(NOT "${entries_push}" STREQUAL "" AND NOT "${entries_pull_request}" STREQUAL ""
           AND NOT "${entries_push}" STREQUAL "${entries_pull_request}")
            string(JOIN ", " push_text ${entries_push})
            string(JOIN ", " pull_request_text ${entries_pull_request})
            decode("${push_text}" push_text)
            decode("${pull_request_text}" pull_request_text)
            string(APPEND problems "  ${name}:${key_push},${key_pull_request}: the lists under push and pull_request differ, and "
                                   "the two must be the same:\n"
                                   "      push: ${push_text}\n"
                                   "      pull_request: ${pull_request_text}\n")
        endif()
    endif()

    if(NOT has_list)
        list(APPEND unlisted "${name}")
        continue()
    endif()
    # A workflow whose every ctest command selects the lint's tests is the lint; any other runs the checks.
    if(ctest_commands EQUAL 0 OR ctest_more GREATER 0)
        set(suite TRUE)
    else()
        set(suite FALSE)
    endif()
    list(APPEND listed "${name}")
    set(listed_name_${n} "${name}")
    set(listed_items_${n} ${ignore_push} ${ignore_pull_request})
    set(listed_suite_${n} ${suite})
    math(EXPR n "${n} + 1")
endforeach()

if("${workflow_files}" STREQUAL "")
    string(APPEND problems "  found no workflow (*.yml or *.yaml) in .github/workflows\n")
elseif(unreadable EQUAL 0)
    if("${filtered}" STREQUAL "")
        string(APPEND problems "  found no workflow with a push or a pull_request trigger, so there is no list to hold\n")
    elseif("${listed}" STREQUAL "")
        string(APPEND problems "  found no workflow with a paths-ignore list, so there is no list to hold\n")
    endif()
endif()
if(read_count EQUAL 0)
    string(APPEND problems "  found no file that a check reads: no script below CHECK_DIRS names one as \${SOURCE_DIR}/<name>, "
                           "and READS names none\n")
endif()

if(same_count GREATER 1)
    set(differ FALSE)
    set(shown "")
    foreach(i RANGE 1 ${same_count})
        string(JOIN ", " text ${same_entries_${i}})
        decode("${text}" text)
        string(APPEND shown "      ${same_name_${i}}:${same_line_${i}}, ${same_kind_${i}}: ${text}\n")
        if(NOT "${same_entries_${i}}" STREQUAL "${same_entries_1}")
            set(differ TRUE)
        endif()
    endforeach()
    if(differ)
        string(APPEND problems "  the lists differ, and with SAME_LISTS every one must be the same:\n${shown}")
    endif()
endif()

# ── each list against the checkout ───────────────────────────────────────────
set(input_regex "(^|/)(CMakeLists\\.txt|CMakePresets\\.json)$|\\.(cmake|cpp|hpp|inl)$|\\.cmake\\.in$|^\\.clang-tidy$|^\\.github/")
set(summaries "")
if(n GREATER 0)
    math(EXPR last "${n} - 1")
    foreach(i RANGE ${last})
        set(name "${listed_name_${i}}")
        set(items "${listed_items_${i}}")
        set(suite "${listed_suite_${i}}")
        set(distinct "")
        foreach(item IN LISTS items)
            string(REGEX REPLACE "^[0-9]+\\|" "" entry "${item}")
            list(APPEND distinct "${entry}")
        endforeach()
        list(REMOVE_DUPLICATES distinct)

        set(texts "")
        set(workflow_covered "")
        foreach(entry IN LISTS distinct)
            set(at "")                      # the lines that the entry is on
            foreach(item IN LISTS items)
                string(REGEX REPLACE "^([0-9]+)\\|.*$" "\\1" line "${item}")
                string(REGEX REPLACE "^[0-9]+\\|" "" text "${item}")
                if(text STREQUAL entry)
                    list(APPEND at "${line}")
                endif()
            endforeach()
            string(JOIN "," at ${at})
            set(where "${name}:${at}")
            decode("${entry}" shown)

            # Each entry is a file name, or <dir>/**: the files that it covers.
            if(entry MATCHES "^([A-Za-z0-9_./-]+)/\\*\\*$")
                set(prefix "${CMAKE_MATCH_1}/")
                files_at("${CMAKE_MATCH_1}" TRUE covered)
            elseif(entry MATCHES "^[A-Za-z0-9_./-]+$")
                set(prefix "")
                set(covered "")
                if(entry IN_LIST all_files)
                    set(covered "${entry}")
                endif()
            else()
                string(APPEND problems "  ${where}: '${shown}' is neither a file name nor <dir>/**, and this check does not "
                                       "guess what another pattern matches\n")
                continue()
            endif()
            list(APPEND texts "${shown}")
            list(APPEND workflow_covered ${covered})
            if("${covered}" STREQUAL "")
                string(APPEND problems "  ${where}: ${shown} matches no file of the checkout\n")
            endif()

            set(inputs ${covered})
            list(FILTER inputs INCLUDE REGEX "${input_regex}")
            foreach(file IN LISTS covered)
                if(file IN_LIST INPUTS_files)
                    list(APPEND inputs "${file}")
                endif()
            endforeach()
            list(REMOVE_DUPLICATES inputs)
            list(SORT inputs)
            list(LENGTH inputs input_count)
            if(input_count EQUAL 1)
                string(APPEND problems "  ${where}: ${shown} covers the build input ${inputs}\n")
            elseif(input_count GREATER 1)
                list(GET inputs 0 example)
                string(APPEND problems "  ${where}: ${shown} covers ${input_count} build inputs, such as ${example}\n")
            endif()

            if(NOT suite)
                continue()
            endif()
            foreach(read IN LISTS reads)
                string(REGEX REPLACE "\\|[^|]*$" "" read_name "${read}")
                string(REGEX REPLACE "^.*\\|" "" reader "${read}")
                set(covers FALSE)
                if(prefix STREQUAL "" AND read_name STREQUAL entry)
                    set(covers TRUE)
                elseif(NOT prefix STREQUAL "")
                    string(FIND "${read_name}" "${prefix}" found_at)
                    if(found_at EQUAL 0)
                        set(covers TRUE)
                    endif()
                endif()
                if(covers)
                    string(APPEND problems "  ${where}: ${shown} covers ${read_name}, which ${reader}, and ${name} runs the "
                                           "checks\n")
                endif()
            endforeach()
        endforeach()

        list(REMOVE_DUPLICATES workflow_covered)
        list(LENGTH workflow_covered covered_count)
        set(files_word "files")
        if(covered_count EQUAL 1)
            set(files_word "file")
        endif()
        string(JOIN ", " texts_text ${texts})
        get_filename_component(base "${name}" NAME)
        set(kind_text "")
        if(NOT suite)
            set(kind_text ", and runs only the lint")
        endif()
        list(APPEND summaries "${base} ignores ${texts_text} (${covered_count} ${files_word}${kind_text})")
    endforeach()
endif()

base_names("${filtered}" filtered_text)
if(NOT problems STREQUAL "")
    message(FATAL_ERROR "the paths-ignore lists of the workflows that a push or a pull request starts (${filtered_text}), but:\n"
                        "${problems}")
endif()

base_names("${unlisted}" unlisted_text)
base_names("${skipped}" skipped_text)
string(JOIN "; " summaries_text ${summaries})
set(same_text "")
if(same_lists)
    set(same_text ", every list the same")
endif()
message(STATUS "ci paths: ${summaries_text}${same_text}; no list: ${unlisted_text}; skipped, with neither trigger: "
               "${skipped_text}; ${read_count} files are read by the checks, and no workflow that runs them ignores one, nor "
               "a build input")
