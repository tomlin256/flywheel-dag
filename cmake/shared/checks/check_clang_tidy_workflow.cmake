# check_clang_tidy_workflow.cmake — a project's clang-tidy workflow runs the whole gate, at the LLVM major that the project
# registers it with, on the legs that the project names.
#
# Run by a project's ctest as
#
#   cmake -DSOURCE_DIR=<dir> -DWORKFLOW=<path> -DOPTION_NAME=<name> -DMAJOR=<n> -DLEGS=<runner>:<preset>;...
#         [-DCONFIGURE_WITH=<arg>;...] -P check_clang_tidy_workflow.cmake
#
# A workflow cannot be run in a test, so this holds what a run would find out late, or not at all. WORKFLOW is the workflow's path
# relative to SOURCE_DIR; OPTION_NAME is the project's option that turns the gate on, and MAJOR the LLVM major that the project
# registers the gate with, the MAJOR of build_tools_add_clang_tidy_tests; LEGS are the legs that the workflow runs, each a runner
# and a preset; and CONFIGURE_WITH is what every configure passes besides, as the strict flags -Werror=author;-Werror=deprecated.
# It reads the workflow and SOURCE_DIR's CMakePresets.json, needs no clang-tidy and no build, and holds one layout: a job whose
# matrix's legs each name a runner (os:) and a preset (preset:), with an install step for each kind of runner. What it holds:
#
#   - The major. LLVM_MAJOR is set on one line, in the workflow's env, and is MAJOR, and no line writes a major where $LLVM_MAJOR
#     goes: no clang-tidy-<n> or clang-tidy <n>, as a package, a tool or a step's name says it, and no
#     llvm-toolchain-<codename>-<n>, apt.llvm.org's repository. A major moved in one place only is otherwise a red
#     clang_tidy_version after the push.
#   - The tool. A runner whose name starts with ubuntu is an apt leg, and one whose name starts with macos a Homebrew leg; LEGS
#     names no other. Where there is an apt leg, a line adds apt.llvm.org's source llvm-toolchain-<codename>-$LLVM_MAJOR, an
#     apt-get install line installs clang-tidy-$LLVM_MAJOR by that name, and a line writes CLANG_TIDY=clang-tidy-$LLVM_MAJOR to
#     $GITHUB_ENV; where there is a Homebrew leg, a line writes CLANG_TIDY=$(brew --prefix llvm)/bin/clang-tidy to it. Each write
#     of CLANG_TIDY writes one of the two, exactly: with a prefix or a suffix it names another tool. Nothing else sets it: every
#     command that names $GITHUB_ENV is echo "<NAME>=<value>" >> "$GITHUB_ENV", its name written out, no other command names
#     CLANG_TIDY but by a reference to it ($CLANG_TIDY, ${CLANG_TIDY} or ${{ env.CLANG_TIDY }}), and no env: sets it. A step that
#     writes it has no if: but runner.os == 'Linux', where it writes the apt tool, or runner.os == 'macOS', where it writes
#     Homebrew's, so that no leg is left without its tool.
#   - The configure. Every cmake command that configures, which is each but cmake --build, --install, --open, -E, -P,
#     --find-package, --version, --help, --list-presets and --system-information, turns the gate on with
#     -D<OPTION_NAME>="$CLANG_TIDY" once, typed or not (-D<OPTION_NAME>:FILEPATH=) and in one word or two (-D <OPTION_NAME>=), and
#     passes every argument of CONFIGURE_WITH, each a word of its own; it sets no variable of a -D argument of CONFIGURE_WITH
#     again, unsets neither them nor the option with a -U whose pattern matches their names, loads no cache script with -C, and
#     passes no -Wno- argument, each of which can undo the rest. There is one at least. Without the option a leg selects no
#     clang_tidy_ test, and without the strict flags a CMake warning cannot fail it.
#   - The run. Every ctest command tests --preset ${{ matrix.preset }} and selects the gate's tests with one -R '^clang_tidy_' and
#     nothing else: no -E, second -R, --tests-regex, -L, -LE, -I, -U, --rerun-failed, --out-of-date, --tests-from-file,
#     --exclude-from-file or fixture exclusion (-FA, -FS, -FC), in their long forms too; it names no other tree or presets
#     (--test-dir, --build-dir, --presets-file), says no --no-tests but --no-tests=error, in one word, and forwards nothing to the
#     tests (--), and no line of the workflow names CTEST_NO_TESTS_ACTION. One of them at least runs the tests; one that does not
#     lists them (-N, --show-only, --print-labels), prints the version, the help or the presets, or runs a script or a dashboard
#     (-S, -SP, -D, -T, -M, --build-and-test). A leg whose gate is off, as one whose tool is not written, selects no test, so each
#     leg's test preset, as CMakePresets.json resolves it through its inherits (CMakeUserPresets.json aside), has the
#     execution.noTestsAction error, or every ctest command that runs the tests says --no-tests=error; a preset of the chain that
#     inherits one that CMakePresets.json does not hold, or one that inherits it, is refused.
#   - What runs a run and fails with it. A run of the tests is a command of its own: no |, |&, ||, && or & follows it, where a
#     pipe's status is its last command's, || and && go on past its failure and & leaves it in the background, and no && or ||
#     comes before it, which can skip it, nor an exit or an exec of a program in its step, after which the shell runs no line. A
#     step that runs them holds no compound command (if, case, for, select, while, until, a group in { } or ( ), a function) and
#     no here-document, inside which a line that this check reads as a run might never run; no step that configures or runs ctest
#     has an if:, and the job has none. The default shell, or shell: bash, runs every step, each of which stops at a failing
#     command, so no shell: names another or gives bash arguments of its own; no command turns that off (set +e, set +o errexit,
#     shopt -u -o errexit) or sets a trap; and no line says continue-on-error, || true or || :.
#   - The legs. The job runs on ${{ matrix.os }}; the matrix holds include: alone, a block below its key, one leg to each of its
#     items, where exclude: leaves legs out and any other key makes a leg of each of its values with each of the others'; the
#     matrix's legs, its os: and preset: values paired in order, are exactly LEGS, each once, in any order; each preset is the
#     name of a configure preset and of a test preset of CMakePresets.json; and every --preset says ${{ matrix.preset }}, a word
#     of its own in quotes or not, after a space or an =, so that the tree that is configured is the tree that is tested.
#
# It reads the workflow's YAML so far as to find each step and the text that its run: gives the shell, a CR alone and one before a
# line feed each a line break, as YAML reads them. A line whose first character other than a space or a tab is # is a comment,
# outside a block scalar; the lines of a block scalar are the lines after its key that are more indented than the key. The shell's
# text is the rest of a run: line and the lines of a run: | block, without the block's indentation, and nothing else is: another
# key's block, as an env: value, is not. A run: > block, whose lines YAML folds into one, a run: value that goes on past its line,
# and one that YAML does not read as plain text (in quotes, an anchor, an alias or a tag) are refused. A step is an item of a
# steps: list, with every line below it; a key is a name, or one in quotes, followed by a colon, and its value loses a comment, a
# # after white space. The shell's text is read as bash reads it: a # at the start of a word starts a comment, a line that ends in
# a \ outside a comment goes on in the next, which ends it where it is empty, and a command ends at |, |&, ||, &&, & and ; outside
# quotes, and at the end of a line that does not end in one of the first four. A command's words are what white space outside
# quotes divides, a $(...), a <(...), a >(...), a `...`, a ${...} and a ${{ ... }} each inside one word, read with their quotes
# and the \ that escapes a character dropped. Its program is its first word but any NAME=value, a redirection, and time, env,
# sudo, command or exec with the options after them and the word after an option that takes one (sudo -u <user>), and is cmake or
# ctest by its name after the last /; command -v and -V run nothing. A variable of the env is read in the three forms that a
# workflow can write it, $NAME, ${NAME} and ${{ env.NAME }}. So a rule is not met by a comment, and a comment that mentions one
# does not break it. What it does not hold: the triggers and their paths-ignore lists (check_ci_paths.cmake); a step's
# working-directory; what an action that a step uses does; a command that a script, a function or a variable runs; and the words
# that the shell makes from a variable, a glob, a brace or a $'...'.
#
# SOURCE_DIR is a parameter so that a hand-made change can be made to a scratch copy of a project and must fail here.

cmake_minimum_required(VERSION 4.0)

string(CONCAT usage "usage: cmake -DSOURCE_DIR=<dir> -DWORKFLOW=<path> -DOPTION_NAME=<name> -DMAJOR=<n> "
                    "-DLEGS=<runner>:<preset>;... [-DCONFIGURE_WITH=<arg>;...] -P check_clang_tidy_workflow.cmake")
if("${SOURCE_DIR}" STREQUAL "")
    message(FATAL_ERROR "SOURCE_DIR is not set\n${usage}")
endif()
if(NOT IS_DIRECTORY "${SOURCE_DIR}")
    message(FATAL_ERROR "SOURCE_DIR ${SOURCE_DIR} is not a directory\n${usage}")
endif()
cmake_path(ABSOLUTE_PATH SOURCE_DIR NORMALIZE)
string(REGEX REPLACE "(.)/+$" "\\1" SOURCE_DIR "${SOURCE_DIR}")
if("${WORKFLOW}" STREQUAL "")
    message(FATAL_ERROR "WORKFLOW is not set: it is the workflow's path relative to SOURCE_DIR, as "
                        ".github/workflows/clang-tidy.yml\n${usage}")
endif()
if(IS_ABSOLUTE "${WORKFLOW}")
    message(FATAL_ERROR "WORKFLOW is ${WORKFLOW}, and it is the workflow's path relative to SOURCE_DIR\n${usage}")
endif()
if("${OPTION_NAME}" STREQUAL "")
    message(FATAL_ERROR "OPTION_NAME is not set: it names the project's option that turns the gate on\n${usage}")
endif()
if(NOT OPTION_NAME MATCHES "^[A-Za-z_][A-Za-z0-9_]*$")
    message(FATAL_ERROR "OPTION_NAME is '${OPTION_NAME}', not an option's name of letters, digits and underscores\n${usage}")
endif()
if("${MAJOR}" STREQUAL "")
    message(FATAL_ERROR "MAJOR is not set: it is the LLVM major that the project registers the gate with\n${usage}")
endif()
if(NOT MAJOR MATCHES "^[0-9]+$")
    message(FATAL_ERROR "MAJOR is '${MAJOR}', not a number\n${usage}")
endif()

# The legs, each <runner>:<preset>, and the kind of each runner: apt_legs and brew_legs.
set(legs "")
set(apt_legs "")
set(brew_legs "")
set(bad "")
foreach(leg IN LISTS LEGS)
    if(leg STREQUAL "")
        continue()
    endif()
    if(NOT leg MATCHES "^([A-Za-z0-9_.-]+):([A-Za-z0-9_.-]+)$")
        string(APPEND bad "\n  '${leg}' is not <runner>:<preset>")
        continue()
    endif()
    set(runner "${CMAKE_MATCH_1}")
    if(leg IN_LIST legs)
        string(APPEND bad "\n  '${leg}' is named twice")
        continue()
    endif()
    if(runner MATCHES "^ubuntu")
        list(APPEND apt_legs "${leg}")
    elseif(runner MATCHES "^macos")
        list(APPEND brew_legs "${leg}")
    else()
        string(APPEND bad "\n  '${leg}' runs on ${runner}, which is neither an Ubuntu runner, whose name starts with ubuntu, nor a "
                          "macOS one, whose name starts with macos: this check knows how each of those installs clang-tidy")
        continue()
    endif()
    list(APPEND legs "${leg}")
endforeach()
if(NOT bad STREQUAL "")
    message(FATAL_ERROR "LEGS names what this check cannot hold:${bad}\n${usage}")
endif()
if(legs STREQUAL "")
    message(FATAL_ERROR "LEGS is not set: it names the workflow's legs, each <runner>:<preset>\n${usage}")
endif()
set(configure_with "")
set(configure_with_variables "")
foreach(argument IN LISTS CONFIGURE_WITH)
    if(argument STREQUAL "")
        continue()
    endif()
    if(argument MATCHES "[ \t\"']")
        string(APPEND bad "\n  '${argument}' is not one word: it holds white space or a quote")
    endif()
    list(APPEND configure_with "${argument}")
    if(argument MATCHES "^-D([A-Za-z0-9_.+-]+)(:[A-Za-z]+)?=")
        list(APPEND configure_with_variables "${CMAKE_MATCH_1}")
    endif()
endforeach()
if(NOT bad STREQUAL "")
    message(FATAL_ERROR "CONFIGURE_WITH names what a configure line cannot be held to:${bad}\n${usage}")
endif()

set(missing "")
foreach(file IN ITEMS "${SOURCE_DIR}/${WORKFLOW}" "${SOURCE_DIR}/CMakePresets.json")
    if(NOT EXISTS "${file}" OR IS_DIRECTORY "${file}")
        string(APPEND missing "\n  ${file} does not exist")
    endif()
endforeach()
if(NOT missing STREQUAL "")
    message(FATAL_ERROR "the clang-tidy workflow cannot be read:${missing}")
endif()

# ── reading the shell ────────────────────────────────────────────────────────
# shown(<out> <text>): <text> as the workflow writes it, without the white space at its ends, for a message.
function(shown out text)
    string(REPLACE "<backslash>" "\\" text "${text}")
    string(REPLACE "<semicolon>" ";" text "${text}")
    string(REPLACE "<lbracket>" "[" text "${text}")
    string(REPLACE "<rbracket>" "]" text "${text}")
    string(STRIP "${text}" text)
    set(${out} "${text}" PARENT_SCOPE)
endfunction()

# env_reference(<name> <out>): a regular expression for a reference to a variable of the workflow's env, in the three forms that a
# workflow can write one.
function(env_reference name out)
    set(${out} "(\\$${name}|\\$\\{${name}\\}|\\$\\{\\{ *env\\.${name} *\\}\\})" PARENT_SCOPE)
endfunction()
env_reference(LLVM_MAJOR major_ref)
env_reference(CLANG_TIDY tool_ref)

# One token of the shell's text, tried in this order: a character that a \ escapes, the characters that a CMake list would read
# otherwise, a quoted string, a command or process substitution, an expansion of GitHub's or of the shell's, a redirection, an
# operator, white space, a #, a run of other characters, and any other one character. A $(...), a <(...) and a >(...) hold one
# level of parentheses.
string(CONCAT shell_token
    "<backslash>(<[a-z]+>|.)?|<semicolon>|<lbracket>|<rbracket>|"
    "'[^']*'|\"(<backslash>(<[a-z]+>|.)|[^\"])*\"|`[^`]*`|"
    "[$<>]\\(([^()]|\\([^()]*\\))*\\)|\\$\\{\\{([^}]|\\}[^}])*\\}\\}|\\$\\{[^}]*\\}|"
    "[0-9]*(&>>?|[<>]&[0-9-]*|>[|>]?|<<<|<<-?|<>?)|"
    "[|]&|&&|[|][|]|[|]|&|[ \t]+|#|[^ \t'\"`$&|<>#]+|.")
set(shell_operator "^([|]&|&&|[|][|]|[|]|&|<semicolon>)$")
# A word of a command, and one piece of a word.
set(word_piece "<backslash>(<[a-z]+>|.)?|'[^']*'|\"(<backslash>(<[a-z]+>|.)|[^\"])*\"|`[^`]*`|[$<>]\\(([^()]|\\([^()]*\\))*\\)")
string(APPEND word_piece "|\\$\\{\\{([^}]|\\}[^}])*\\}\\}|\\$\\{[^}]*\\}")
set(shell_word "(${word_piece}|[^ \t'\"`$<]|[$<'\"`])+")
string(APPEND word_piece "|[^'\"`$<]+|.")

# shell_lines(<out> <lines>): the lines that bash reads in <lines>, the lines of a step's run: each without its comment, which a # at
# the start of a word starts, and joined to the next where it ends in a \ that escapes nothing, the \ dropped.
function(shell_lines out lines)
    set(found "")
    set(pending "")
    set(word_start TRUE)
    foreach(line IN LISTS lines)
        string(REGEX MATCHALL "${shell_token}" tokens "${line}")
        list(LENGTH tokens count)
        set(n 0)
        set(continued FALSE)
        foreach(token IN LISTS tokens)
            math(EXPR n "${n} + 1")
            if(token STREQUAL "#" AND word_start)
                break()
            endif()
            if(token STREQUAL "<backslash>" AND n EQUAL count)
                set(continued TRUE)
                break()
            endif()
            string(APPEND pending "${token}")
            if(token MATCHES "^[ \t]+$" OR token MATCHES "${shell_operator}")
                set(word_start TRUE)
            else()
                set(word_start FALSE)
            endif()
        endforeach()
        if(NOT continued)
            if(NOT pending MATCHES "^[ \t]*$")
                list(APPEND found "${pending}")
            endif()
            set(pending "")
            set(word_start TRUE)
        endif()
    endforeach()
    if(NOT pending MATCHES "^[ \t]*$")
        list(APPEND found "${pending}")
    endif()
    set(${out} "${found}" PARENT_SCOPE)
endfunction()

# shell_commands(<out> <lines>): the commands of the shell's lines <lines>, a list. A command ends at an operator outside quotes, and
# at the end of a line that does not end in |, |&, || or &&, which bash reads on into the next. Sets <out>_after and <out>_before, the
# operator after and before each (<end> at the end of a line, <start> at the start of the text), <out>_line, the line that holds
# each, and <out>_heredoc, whether it holds a << that opens a here-document.
function(shell_commands out lines)
    set(found "")
    set(after "")
    set(befores "")
    set(holders "")
    set(heredocs "")
    set(before "<start>")
    foreach(line IN LISTS lines)
        string(REGEX MATCHALL "${shell_token}" tokens "${line}")
        set(command "")
        set(heredoc FALSE)
        foreach(token IN LISTS tokens)
            if(token MATCHES "${shell_operator}")
                string(STRIP "${command}" command)
                if(NOT command STREQUAL "")
                    list(APPEND found "${command}")
                    list(APPEND after "${token}")
                    list(APPEND befores "${before}")
                    list(APPEND holders "${line}")
                    list(APPEND heredocs ${heredoc})
                endif()
                set(before "${token}")
                set(command "")
                set(heredoc FALSE)
            else()
                if(token MATCHES "^[0-9]*<<-?$")
                    set(heredoc TRUE)
                endif()
                string(APPEND command "${token}")
            endif()
        endforeach()
        string(STRIP "${command}" command)
        if(NOT command STREQUAL "")
            list(APPEND found "${command}")
            list(APPEND after "<end>")
            list(APPEND befores "${before}")
            list(APPEND holders "${line}")
            list(APPEND heredocs ${heredoc})
            set(before "<end>")
        endif()
    endforeach()
    set(${out} "${found}" PARENT_SCOPE)
    set(${out}_after "${after}" PARENT_SCOPE)
    set(${out}_before "${befores}" PARENT_SCOPE)
    set(${out}_line "${holders}" PARENT_SCOPE)
    set(${out}_heredoc "${heredocs}" PARENT_SCOPE)
endfunction()

# words(<out> <command>): the words of a command, each with its quotes and the \ that escapes a character dropped, as bash reads it.
# The text of a $(...), a `...`, a ${...} and a ${{ ... }} is kept as it is written.
function(words out command)
    string(REGEX MATCHALL "${shell_word}" found "${command}")
    set(bare "")
    foreach(word IN LISTS found)
        string(REGEX MATCHALL "${word_piece}" pieces "${word}")
        set(plain "")
        foreach(piece IN LISTS pieces)
            if(piece MATCHES "^'(.*)'$")
                string(APPEND plain "${CMAKE_MATCH_1}")
            elseif(piece MATCHES "^\"(.*)\"$")
                string(REGEX REPLACE "<backslash>(<backslash>|\"|`|[$])" "\\1" inner "${CMAKE_MATCH_1}")
                string(APPEND plain "${inner}")
            elseif(piece MATCHES "^<backslash>(.*)$")
                string(APPEND plain "${CMAKE_MATCH_1}")
            else()
                string(APPEND plain "${piece}")
            endif()
        endforeach()
        list(APPEND bare "${plain}")
    endforeach()
    set(${out} "${bare}" PARENT_SCOPE)
endfunction()

# env_write(<words> <name> <value>): where the command of <words> is echo "<NAME>=<value>" >> "$GITHUB_ENV", the one form of a write
# to $GITHUB_ENV that this check reads, sets <name> and <value>; otherwise sets <name> to "". The last > or >> names the file.
function(env_write words name_out value_out)
    set(rest "")
    set(target "")
    set(take FALSE)
    foreach(word IN LISTS words)
        if(take)
            set(target "${word}")
            set(take FALSE)
        elseif(word MATCHES "^>>?$")
            set(take TRUE)
        elseif(word MATCHES "^>>?(.+)$")
            set(target "${CMAKE_MATCH_1}")
        else()
            list(APPEND rest "${word}")
        endif()
    endforeach()
    set(${name_out} "" PARENT_SCOPE)
    list(LENGTH rest count)
    if(target MATCHES "^(\\$GITHUB_ENV|\\$\\{GITHUB_ENV\\})$" AND count EQUAL 2)
        list(GET rest 0 program)
        list(GET rest 1 assignment)
        if(program STREQUAL "echo" AND assignment MATCHES "^([A-Za-z_][A-Za-z0-9_]*)=(.*)$")
            set(${name_out} "${CMAKE_MATCH_1}" PARENT_SCOPE)
            set(${value_out} "${CMAKE_MATCH_2}" PARENT_SCOPE)
        endif()
    endif()
endfunction()

# matches_glob(<name> <glob> <out>): whether <name> matches <glob>, a pattern of -U, where * stands for any text and ? for one
# character.
function(matches_glob name glob out)
    string(REGEX REPLACE "([.+^()|$])" "\\\\\\1" pattern "${glob}")
    string(REPLACE "*" ".*" pattern "${pattern}")
    string(REPLACE "?" "." pattern "${pattern}")
    if("${name}" MATCHES "^${pattern}$")
        set(${out} TRUE PARENT_SCOPE)
    else()
        set(${out} FALSE PARENT_SCOPE)
    endif()
endfunction()

# ── the workflow's YAML ──────────────────────────────────────────────────────
file(READ "${SOURCE_DIR}/${WORKFLOW}" yaml)
# file(READ) drops the CR of a CRLF, and YAML reads a CR alone as a line break too.
string(REPLACE "\r" "\n" yaml "${yaml}")
# The characters that a CMake list gives meaning to, so that a line, a command and a word can each be an item of one.
string(REPLACE "\\" "<backslash>" yaml "${yaml}")
string(REPLACE ";" "<semicolon>" yaml "${yaml}")
string(REPLACE "[" "<lbracket>" yaml "${yaml}")
string(REPLACE "]" "<rbracket>" yaml "${yaml}")
# Its lines, each an item, the empty ones among them.
string(REPLACE "\n" ";" raw_lines "${yaml}")

set(failures "")
# A key line: an item's - or not, a key, plain or in quotes, a colon, and its value.
set(key_line "^(-[ \t]+)?([A-Za-z0-9_.-]+|\"[^\"]*\"|'[^']*')[ \t]*:([ \t]+(.*))?$")
# yaml_lines, the YAML's text outside the steps' shell; yaml_key_lines, its key lines outside a block scalar; and for each step n,
# step_<n>_first, its first line, step_<n>_if, "=" and its if:'s value where it has one, and step_<n>_run, the lines of its shell.
set(yaml_lines "")
set(yaml_key_lines "")
set(steps 0)
set(step 0)
set(in_steps FALSE)
set(steps_col -1)
set(item_col -1)
set(block_col -1)
set(block_kind "")
set(block_indent -1)
set(run_col -1)
set(matrix_col -1)
set(matrix_key_col -1)
foreach(line IN LISTS raw_lines)
    if(line MATCHES "^[ \t]*$")
        # A blank line inside a step's run: | is an empty line of its shell, which ends a command that a \ carries on to it.
        if(block_col GREATER_EQUAL 0 AND block_kind STREQUAL "run")
            list(APPEND step_${step}_run "")
        endif()
        continue()
    endif()
    string(REGEX MATCH "^[ \t]*" lead "${line}")
    string(LENGTH "${lead}" indent)
    string(SUBSTRING "${line}" ${indent} -1 content)

    # A line of an open block scalar: the shell's, without the block's indentation, where the block is a step's run: |.
    if(block_col GREATER_EQUAL 0 AND indent GREATER block_col)
        if(block_kind STREQUAL "run")
            if(block_indent LESS 0)
                set(block_indent ${indent})
            endif()
            if(indent GREATER_EQUAL block_indent)
                string(SUBSTRING "${line}" ${block_indent} -1 text)
            else()
                set(text "${content}")
            endif()
            list(APPEND step_${step}_run "${text}")
        else()
            list(APPEND yaml_lines "${line}")
        endif()
        continue()
    endif()
    if(content MATCHES "^#")
        continue()
    endif()
    set(block_col -1)

    # A line that goes on a plain run: value, which YAML folds into it.
    if(run_col GREATER_EQUAL 0 AND indent GREATER run_col AND NOT content MATCHES "${key_line}")
        shown(text "${line}")
        string(APPEND failures "\n  a run: value goes on past its line, and YAML folds its lines into one, which the shell reads otherwise "
                               "than they are written: write it as a run: | block:\n      ${text}")
        set(run_col -1)
        continue()
    endif()
    set(run_col -1)

    # The steps: the items of a steps: list, each with the lines below it.
    set(item FALSE)
    if(content MATCHES "^-([ \t]|$)")
        set(item TRUE)
    endif()
    if(in_steps)
        if(item_col LESS 0)
            if(item AND indent GREATER_EQUAL steps_col)
                set(item_col ${indent})
            else()
                set(in_steps FALSE)
            endif()
        elseif(indent LESS item_col OR (indent EQUAL item_col AND NOT item))
            set(in_steps FALSE)
        endif()
        if(in_steps AND item AND indent EQUAL item_col)
            math(EXPR steps "${steps} + 1")
            set(step ${steps})
            set(step_${step}_first "${line}")
            set(step_${step}_if "")
            set(step_${step}_run "")
        endif()
    endif()
    if(NOT in_steps)
        set(step 0)
    endif()

    string(REGEX REPLACE "[ \t]+#.*$" "" code "${line}")
    if(NOT content MATCHES "${key_line}")
        list(APPEND yaml_lines "${code}")
        continue()
    endif()
    list(APPEND yaml_key_lines "${line}")
    set(key "${CMAKE_MATCH_2}")
    set(value "${CMAKE_MATCH_4}")
    string(LENGTH "${CMAKE_MATCH_1}" dash)
    math(EXPR key_col "${indent} + ${dash}")
    string(REGEX REPLACE "^[\"'](.*)[\"']$" "\\1" key "${key}")
    string(REGEX REPLACE "(^|[ \t]+)#.*$" "" value "${value}")
    string(STRIP "${value}" value)
    set(unquoted "${value}")
    string(REGEX REPLACE "^\"(.*)\"$" "\\1" unquoted "${unquoted}")
    string(REGEX REPLACE "^'(.*)'$" "\\1" unquoted "${unquoted}")
    shown(text "${line}")

    # A matrix holds include: alone, a block below its key, one leg to each item: its keys are the key lines below it at the
    # first one's column.
    if(matrix_col GREATER_EQUAL 0)
        if(key_col GREATER matrix_col)
            if(matrix_key_col LESS 0)
                set(matrix_key_col ${key_col})
            endif()
            if(key_col EQUAL matrix_key_col AND NOT key STREQUAL "include")
                string(APPEND failures "\n  the matrix has ${key}:, and holds include: alone, one leg to each of its items: exclude: "
                                       "leaves legs out, and any other key makes a leg of each of its values with each of the "
                                       "others', legs that LEGS does not name:\n      ${text}")
            endif()
        else()
            set(matrix_col -1)
        endif()
    endif()
    if(key STREQUAL "matrix")
        set(matrix_col ${key_col})
        set(matrix_key_col -1)
        if(NOT value STREQUAL "")
            string(APPEND failures "\n  the matrix is written on its key's line, where this check does not read its legs: write it "
                                   "as a block below its key that holds include: alone:\n      ${text}")
        endif()
    endif()

    if(NOT key STREQUAL "run")
        list(APPEND yaml_lines "${code}")
    endif()

    if(key STREQUAL "steps")
        set(in_steps TRUE)
        set(steps_col ${key_col})
        set(item_col -1)
        set(step 0)
    elseif(key STREQUAL "if")
        if(step GREATER 0)
            set(step_${step}_if "=${unquoted}")
        else()
            string(APPEND failures "\n  the job has an if:, which can skip it and every run with it:\n      ${text}")
        endif()
    elseif(key STREQUAL "shell" AND NOT unquoted STREQUAL "bash")
        string(APPEND failures "\n  a shell: other than bash, which GitHub runs with -e so that a step stops at a failing command; "
                               "another shell, or bash given arguments of its own, can run on past one:\n      ${text}")
    endif()

    if(value MATCHES "^[|>]")
        set(block_col ${key_col})
        set(block_indent -1)
        set(block_kind other)
        if(key STREQUAL "run" AND value MATCHES "^>")
            string(APPEND failures "\n  a run: > block, whose lines YAML folds into one, which the shell reads otherwise than they are "
                                   "written: write it as a run: | block:\n      ${text}")
        elseif(key STREQUAL "run" AND step GREATER 0)
            set(block_kind run)
        endif()
    elseif(key STREQUAL "run")
        if(value MATCHES "^([\"'&*!%@`{]|<lbracket>)")
            string(APPEND failures "\n  a run: value that YAML does not read as plain text, in quotes, an anchor, an alias or a tag, "
                                   "which this check does not read: write it plain or as a run: | block:\n      ${text}")
        elseif(step GREATER 0 AND NOT value STREQUAL "")
            list(APPEND step_${step}_run "${value}")
        endif()
        set(run_col ${key_col})
    endif()
endforeach()

# key_value(<line> <key> <out>): the value of <key> on a line that sets it, less a trailing comment and quotes.
function(key_value line key out)
    string(REGEX REPLACE "^[ \t]*(-[ \t]+)?${key}:[ \t]*" "" value "${line}")
    string(REGEX REPLACE "[ \t]+#.*$" "" value "${value}")
    string(STRIP "${value}" value)
    string(REGEX REPLACE "^\"(.*)\"$" "\\1" value "${value}")
    string(REGEX REPLACE "^'(.*)'$" "\\1" value "${value}")
    set(${out} "${value}" PARENT_SCOPE)
endfunction()

# key_values(<key> <out>): the values of <key> on the key lines that set it outside a block scalar, in order; a line of a leg of the
# matrix starts with - or not, as in `- os: ubuntu-latest` and `preset: debug-linux-x86_64`.
function(key_values key out)
    set(values "")
    foreach(line IN LISTS yaml_key_lines)
        if(line MATCHES "^[ \t]*(-[ \t]+)?${key}:([ \t]|$)")
            key_value("${line}" ${key} value)
            list(APPEND values "${value}")
        endif()
    endforeach()
    set(${out} "${values}" PARENT_SCOPE)
endfunction()

# One character of a release's codename as the source line writes it: the letters of noble, or $VERSION_CODENAME, or
# ${VERSION_CODENAME}. The class ends in $ because CMake reads a $ followed by a name and { as a reference of a kind it lacks.
set(codename "[A-Za-z_{}$]")

# ── the steps' shell ─────────────────────────────────────────────────────────
set(apt_tool "^clang-tidy-${major_ref}$")
set(brew_tool "$(brew --prefix llvm)/bin/clang-tidy")
set(cmake_modes "^(--build|--install|--open|-E|-P|--find-package|--version|--system-information|--list-presets(=.*)?|--help(-.*)?)$")
string(CONCAT ctest_selectors "^(-E|--exclude-regex|--tests-regex|-L|--label-regex|-LE|--label-exclude|-I|--tests-information|-U|"
                              "--union|--rerun-failed|--out-of-date|--tests-from-file|--exclude-from-file|-FA|--fixture-exclude-any|"
                              "-FS|--fixture-exclude-setup|-FC|--fixture-exclude-cleanup)(=.*)?$")
string(CONCAT ctest_no_runs "^(-N|--show-only(=.*)?|--print-labels|--version(=.*)?|--help.*|--list-presets(=.*)?|-S|-SP|--script|"
                            "--script-new-process|-D.*|--dashboard|-T|--test-action|-M|--test-model|--build-and-test)$")
set(compound_words "^(if|then|elif|else|fi|case|esac|for|select|while|until|do|done|function|coproc|[{]|[}])$")
set(matrix_preset "\\$\\{\\{ *matrix\\.preset *\\}\\}")
set(shell_text "")
set(apt_writes 0)
set(brew_writes 0)
set(configures 0)
set(ctests 0)
set(runs 0)
set(failing_empty_runs 0)
if(steps GREATER 0)
    foreach(step RANGE 1 ${steps})
        shell_lines(logical "${step_${step}_run}")
        list(APPEND shell_text ${logical})
        shell_commands(cmd "${logical}")
        set(step_configures FALSE)
        set(step_ctest FALSE)
        set(step_runs FALSE)
        set(step_compound "")
        set(step_ender "")
        set(step_writes "")
        set(index -1)
        foreach(command IN LISTS cmd)
            math(EXPR index "${index} + 1")
            list(GET cmd_after ${index} after)
            list(GET cmd_before ${index} before)
            list(GET cmd_line ${index} holder)
            list(GET cmd_heredoc ${index} heredoc)
            shown(text "${holder}")
            words(bare "${command}")

            # A compound command or a here-document, which a step that runs the tests may not hold.
            set(first "")
            if(NOT bare STREQUAL "")
                list(GET bare 0 first)
            endif()
            if(step_compound STREQUAL "")
                if(first MATCHES "${compound_words}" OR first MATCHES "^[(]")
                    set(step_compound "${first}")
                elseif(heredoc)
                    set(step_compound "<<")
                else()
                    foreach(word IN LISTS bare)
                        if(word MATCHES "[(][)]$")
                            set(step_compound "${word}")
                            break()
                        endif()
                    endforeach()
                endif()
            endif()

            # CLANG_TIDY is set by echo "CLANG_TIDY=<tool>" >> "$GITHUB_ENV" alone, the one write to $GITHUB_ENV that is read.
            env_write("${bare}" env_name env_value)
            set(names_env FALSE)
            set(names_tool FALSE)
            foreach(word IN LISTS bare)
                if(word MATCHES "(^|[^A-Za-z0-9_])GITHUB_ENV([^A-Za-z0-9_]|$)")
                    set(names_env TRUE)
                endif()
                string(REGEX REPLACE "${tool_ref}" "" rest "${word}")
                if(rest MATCHES "(^|[^A-Za-z0-9_])CLANG_TIDY([^A-Za-z0-9_]|$)")
                    set(names_tool TRUE)
                endif()
            endforeach()
            if(names_env AND env_name STREQUAL "")
                string(APPEND failures "\n  a command names $GITHUB_ENV other than as echo \"<NAME>=<value>\" >> \"$GITHUB_ENV\", the one "
                                       "write to it that this check reads, so what it sets is not held:\n      ${text}")
            elseif(env_name STREQUAL "CLANG_TIDY")
                if(env_value MATCHES "${apt_tool}")
                    math(EXPR apt_writes "${apt_writes} + 1")
                    list(APPEND step_writes apt)
                elseif(env_value STREQUAL brew_tool)
                    math(EXPR brew_writes "${brew_writes} + 1")
                    list(APPEND step_writes brew)
                else()
                    shown(value_text "${env_value}")
                    string(APPEND failures "\n  a line sets CLANG_TIDY to '${value_text}', which is neither clang-tidy-$LLVM_MAJOR, an "
                                           "apt leg's tool, nor ${brew_tool}, a Homebrew leg's, exactly:\n      ${text}")
                endif()
            elseif(names_tool)
                string(APPEND failures "\n  a line sets or names CLANG_TIDY other than by writing it to $GITHUB_ENV with echo "
                                       "\"CLANG_TIDY=<tool>\" >> \"$GITHUB_ENV\", or than by a reference to it:\n      ${text}")
            endif()

            # The program, after the words that set a variable for it or run it, and the options of those, with the word after an
            # option that takes one. command -v and -V only say what a name is, and run nothing.
            set(program "")
            set(args "")
            set(prefix "")
            set(prefixes "")
            set(skip_next FALSE)
            foreach(word IN LISTS bare)
                if(NOT program STREQUAL "")
                    list(APPEND args "${word}")
                    continue()
                endif()
                if(skip_next)
                    set(skip_next FALSE)
                    continue()
                endif()
                string(REGEX REPLACE "^.*/" "" name "${word}")
                if(word MATCHES "^[0-9]*(&>>?|>[|>]?|<<<|<<-?|<>?)$")
                    # A redirection, whose file is the word after it.
                    set(skip_next TRUE)
                elseif(word MATCHES "^[0-9]*(&>|[<>]&|>|<)")
                    # A redirection with its file or descriptor in the word.
                elseif(name MATCHES "^(time|env|sudo|command|exec)$")
                    set(prefix "${name}")
                    list(APPEND prefixes "${name}")
                elseif(NOT prefix STREQUAL "" AND word MATCHES "^-")
                    if(prefix STREQUAL "command" AND word MATCHES "^-[A-Za-z]*[vV]")
                        set(program "<none>")
                    elseif((prefix STREQUAL "sudo" AND word MATCHES "^-[CDgpRrTtUu]$")
                           OR (prefix STREQUAL "env" AND word MATCHES "^-[CSu]$")
                           OR (prefix STREQUAL "exec" AND word STREQUAL "-a"))
                        set(skip_next TRUE)
                    endif()
                elseif(NOT word MATCHES "^[A-Za-z_][A-Za-z0-9_]*=")
                    set(program "${name}")
                endif()
            endforeach()
            # A command after which the shell runs no line of the step: exit, and exec of a program.
            set(ends_shell FALSE)
            if(program STREQUAL "exit" OR ("exec" IN_LIST prefixes AND NOT program STREQUAL ""))
                set(ends_shell TRUE)
            endif()

            # What stops a step at a failing command stays on.
            if(program STREQUAL "set")
                set(errexit_off FALSE)
                set(option_next FALSE)
                foreach(word IN LISTS args)
                    if(option_next AND word STREQUAL "errexit")
                        set(errexit_off TRUE)
                    endif()
                    set(option_next FALSE)
                    if(word MATCHES "^[+][A-Za-z]+$")
                        if(word MATCHES "e")
                            set(errexit_off TRUE)
                        endif()
                        if(word MATCHES "o$")
                            set(option_next TRUE)
                        endif()
                    endif()
                endforeach()
                if(errexit_off)
                    string(APPEND failures "\n  a set turns errexit off, so that the step runs on past a failing command:\n      ${text}")
                endif()
            elseif(program STREQUAL "shopt" AND "errexit" IN_LIST args)
                foreach(word IN LISTS args)
                    if(word MATCHES "^-[A-Za-z]*u")
                        string(APPEND failures "\n  a shopt turns errexit off, so that the step runs on past a failing command:\n      "
                                               "${text}")
                        break()
                    endif()
                endforeach()
            elseif(program STREQUAL "trap")
                string(APPEND failures "\n  a trap, which can end a failing step with the status of its own command:\n      ${text}")
            endif()

            # A cmake command configures where no word of it names another mode.
            set(mode "")
            if(program STREQUAL "cmake")
                foreach(word IN LISTS args)
                    if(word MATCHES "${cmake_modes}")
                        set(mode "${word}")
                        break()
                    endif()
                endforeach()
            endif()
            if(program STREQUAL "cmake" AND mode STREQUAL "")
                math(EXPR configures "${configures} + 1")
                set(step_configures TRUE)
                # -D, -U and -C take their value in the word after them or in their own.
                set(normal "")
                set(joining "")
                foreach(word IN LISTS args)
                    if(NOT joining STREQUAL "")
                        list(APPEND normal "${joining}${word}")
                        set(joining "")
                    elseif(word MATCHES "^-[DUC]$")
                        set(joining "${word}")
                    else()
                        list(APPEND normal "${word}")
                    endif()
                endforeach()
                set(gates 0)
                set(gate FALSE)
                foreach(word IN LISTS normal)
                    if(word MATCHES "^-D${OPTION_NAME}(:[A-Za-z]+)?=(.*)$")
                        math(EXPR gates "${gates} + 1")
                        if(CMAKE_MATCH_2 MATCHES "^${tool_ref}$")
                            set(gate TRUE)
                        endif()
                    elseif(word MATCHES "^-U(.+)$")
                        set(glob "${CMAKE_MATCH_1}")
                        foreach(variable IN ITEMS ${OPTION_NAME} ${configure_with_variables})
                            matches_glob("${variable}" "${glob}" unset)
                            if(unset)
                                shown(word_text "${word}")
                                string(APPEND failures "\n  a configure unsets ${variable} with ${word_text}, so the value that it "
                                                       "is held to is gone:\n      ${text}")
                            endif()
                        endforeach()
                    elseif(word MATCHES "^-C")
                        string(APPEND failures "\n  a configure loads a cache script with -C, which can set the option or a variable "
                                               "of CONFIGURE_WITH again:\n      ${text}")
                    elseif(word MATCHES "^-Wno-")
                        string(APPEND failures "\n  a configure passes ${word}, which can undo an argument of CONFIGURE_WITH:\n      "
                                               "${text}")
                    endif()
                endforeach()
                if(NOT gate)
                    string(APPEND failures "\n  a configure does not turn the gate on with -D${OPTION_NAME}=\"$CLANG_TIDY\", so its leg "
                                           "would select no clang_tidy_ test:\n      ${text}")
                endif()
                if(gates GREATER 1)
                    string(APPEND failures "\n  a configure sets ${OPTION_NAME} ${gates} times, and the last one counts: set it once, "
                                           "to \"$CLANG_TIDY\":\n      ${text}")
                endif()
                foreach(argument IN LISTS configure_with)
                    if(NOT "${argument}" IN_LIST normal)
                        string(APPEND failures "\n  a configure does not pass ${argument}, which CONFIGURE_WITH names:\n      ${text}")
                    endif()
                endforeach()
                foreach(variable IN LISTS configure_with_variables)
                    set(sets 0)
                    foreach(word IN LISTS normal)
                        if(word MATCHES "^-D${variable}(:[A-Za-z]+)?=")
                            math(EXPR sets "${sets} + 1")
                        endif()
                    endforeach()
                    if(sets GREATER 1)
                        string(APPEND failures "\n  a configure sets ${variable} ${sets} times, and the last one counts, where "
                                               "CONFIGURE_WITH sets it once:\n      ${text}")
                    endif()
                endforeach()
            elseif(program STREQUAL "ctest")
                math(EXPR ctests "${ctests} + 1")
                set(step_ctest TRUE)
                set(selects 0)
                set(regexes 0)
                set(others "")
                set(elsewhere "")
                set(no_run FALSE)
                set(no_tests_error FALSE)
                set(on_preset FALSE)
                set(previous "")
                foreach(word IN LISTS args)
                    if(previous STREQUAL "-R")
                        if(word STREQUAL "^clang_tidy_")
                            math(EXPR selects "${selects} + 1")
                        endif()
                    elseif(previous STREQUAL "--preset" AND word MATCHES "^${matrix_preset}$")
                        set(on_preset TRUE)
                    endif()
                    if(word MATCHES "^--preset=${matrix_preset}$")
                        set(on_preset TRUE)
                    endif()
                    set(previous "${word}")
                    if(word STREQUAL "-R")
                        math(EXPR regexes "${regexes} + 1")
                    elseif(word MATCHES "${ctest_selectors}")
                        list(APPEND others "${word}")
                    elseif(word STREQUAL "--no-tests=error")
                        set(no_tests_error TRUE)
                    elseif(word MATCHES "^(--test-dir|--build-dir|--presets-file|--no-tests)(=.*)?$" OR word STREQUAL "--")
                        list(APPEND elsewhere "${word}")
                    elseif(word MATCHES "${ctest_no_runs}")
                        set(no_run TRUE)
                    endif()
                endforeach()
                if(regexes GREATER 1)
                    list(APPEND others "-R")
                endif()
                if(selects EQUAL 0)
                    string(APPEND failures "\n  a ctest command does not select the gate's tests with -R '^clang_tidy_':\n      ${text}")
                endif()
                if(NOT others STREQUAL "")
                    list(REMOVE_DUPLICATES others)
                    string(REPLACE ";" ", " others_text "${others}")
                    string(APPEND failures "\n  a ctest command selects or leaves out tests besides -R '^clang_tidy_', with "
                                           "${others_text}:\n      ${text}")
                endif()
                if(NOT elsewhere STREQUAL "")
                    string(REPLACE ";" ", " elsewhere_text "${elsewhere}")
                    string(APPEND failures "\n  a ctest command says ${elsewhere_text}, which names another tree or presets than the "
                                           "matrix's preset, sets what an empty selection does otherwise than --no-tests=error, in "
                                           "one word, or changes what every test runs:\n      ${text}")
                endif()
                if(NOT on_preset)
                    string(APPEND failures "\n  a ctest command does not test the matrix's preset with --preset \${{ matrix.preset }}:"
                                           "\n      ${text}")
                endif()
                if(NOT no_run)
                    math(EXPR runs "${runs} + 1")
                    set(step_runs TRUE)
                    if(no_tests_error)
                        math(EXPR failing_empty_runs "${failing_empty_runs} + 1")
                    endif()
                    if(after MATCHES "^[|]&?$")
                        string(APPEND failures "\n  a run of the tests is piped, and a pipe's status is its last command's, so a "
                                               "failing run would pass:\n      ${text}")
                    elseif(after STREQUAL "||")
                        string(APPEND failures "\n  a run of the tests is followed by ||, so the step's status is the command's after "
                                               "it and not the run's:\n      ${text}")
                    elseif(after STREQUAL "&&")
                        string(APPEND failures "\n  a run of the tests is followed by &&, and bash goes on past a command that fails "
                                               "before &&, so a failing run would leave the lines after it to decide the step:\n      "
                                               "${text}")
                    elseif(after STREQUAL "&")
                        string(APPEND failures "\n  a run of the tests is put in the background with &, so its status is not the "
                                               "step's:\n      ${text}")
                    endif()
                    if(before STREQUAL "&&" OR before STREQUAL "||")
                        string(APPEND failures "\n  a run of the tests comes after ${before}, so another command's status decides "
                                               "whether it runs:\n      ${text}")
                    endif()
                    if(NOT step_ender STREQUAL "")
                        shown(ender_text "${step_ender}")
                        string(APPEND failures "\n  a run of the tests comes after ${ender_text} in its step, which ends the shell "
                                               "before it:\n      ${text}")
                    endif()
                endif()
            endif()
            if(ends_shell AND step_ender STREQUAL "")
                set(step_ender "${command}")
            endif()
        endforeach()

        shown(step_text "${step_${step}_first}")
        string(REGEX REPLACE "^=" "" step_if "${step_${step}_if}")
        string(REGEX REPLACE "^\\$\\{\\{ *(.*[^ ]) *\\}\\}$" "\\1" step_condition "${step_if}")
        if(NOT step_${step}_if STREQUAL "" AND (step_configures OR step_ctest))
            string(APPEND failures "\n  a step that configures or runs ctest has an if:, which can skip it (if: ${step_if}):\n      "
                                   "${step_text}")
        endif()
        if(step_runs AND NOT step_compound STREQUAL "")
            shown(compound_text "${step_compound}")
            string(APPEND failures "\n  a step that runs the tests holds ${compound_text}, a compound command or a here-document, inside "
                                   "which a line that this check reads as a run may never run: write each run as a line of its own:\n"
                                   "      ${step_text}")
        endif()
        if(NOT step_${step}_if STREQUAL "")
            foreach(kind IN LISTS step_writes)
                if(kind STREQUAL "apt" AND NOT step_condition MATCHES "^runner\\.os *== *'Linux'$")
                    string(APPEND failures "\n  a step that writes the apt tool has an if: other than runner.os == 'Linux', which can "
                                           "leave an apt leg without its tool (if: ${step_if}):\n      ${step_text}")
                elseif(kind STREQUAL "brew" AND NOT step_condition MATCHES "^runner\\.os *== *'macOS'$")
                    string(APPEND failures "\n  a step that writes Homebrew's tool has an if: other than runner.os == 'macOS', which "
                                           "can leave a Homebrew leg without its tool (if: ${step_if}):\n      ${step_text}")
                endif()
            endforeach()
        endif()
    endforeach()
endif()
set(code_lines ${yaml_lines} ${shell_text})
string(JOIN "\n" code ${code_lines})

# ── the major ────────────────────────────────────────────────────────────────
key_values(LLVM_MAJOR llvm_majors)
list(LENGTH llvm_majors major_count)
if(NOT major_count EQUAL 1)
    string(APPEND failures "\n  LLVM_MAJOR is set on ${major_count} lines of the workflow, and must be set once, in its env")
elseif(NOT llvm_majors MATCHES "^[0-9]+$")
    string(APPEND failures "\n  LLVM_MAJOR is '${llvm_majors}', not a number")
elseif(NOT "${llvm_majors}" STREQUAL "${MAJOR}")
    string(APPEND failures "\n  LLVM_MAJOR is ${llvm_majors} and MAJOR is ${MAJOR}, the major that the project registers the gate "
                           "with: clang_tidy_version would fail the run, so move both in one commit")
endif()

# No line writes a major where $LLVM_MAJOR goes, so that there is one place to move.
foreach(line IN LISTS code_lines)
    shown(text "${line}")
    if(line MATCHES "clang-tidy[ -][0-9]")
        string(APPEND failures "\n  a line names the tool with a literal major, where it must say clang-tidy-$LLVM_MAJOR or leave the "
                               "major out:\n      ${text}")
    endif()
    if(line MATCHES "llvm-toolchain-${codename}*-[0-9]")
        string(APPEND failures "\n  a line names apt.llvm.org's repository with a literal major, where it must say "
                               "llvm-toolchain-<codename>-$LLVM_MAJOR:\n      ${text}")
    endif()
endforeach()

# ── the tool ─────────────────────────────────────────────────────────────────
string(REPLACE ";" ", " apt_text "${apt_legs}")
string(REPLACE ";" ", " brew_text "${brew_legs}")
if(NOT apt_legs STREQUAL "")
    if(NOT code MATCHES "llvm-toolchain-${codename}*-${major_ref}")
        string(APPEND failures "\n  no line adds apt.llvm.org's source llvm-toolchain-<codename>-$LLVM_MAJOR, from which the apt legs "
                               "(${apt_text}) install the tool")
    endif()
    # The package's name, after a space or a quote, and before what cannot go on a package's name.
    if(NOT code MATCHES "apt-get install[^\n]*[ \t\"']clang-tidy-${major_ref}([^A-Za-z0-9_.+-]|$)")
        string(APPEND failures "\n  no 'apt-get install' line installs clang-tidy-$LLVM_MAJOR, which the apt legs (${apt_text}) run, "
                               "by that name")
    endif()
endif()
if(NOT apt_legs STREQUAL "" AND apt_writes EQUAL 0)
    string(APPEND failures "\n  no line writes CLANG_TIDY=clang-tidy-$LLVM_MAJOR to $GITHUB_ENV, the tool of the apt legs "
                           "(${apt_text})")
endif()
if(NOT brew_legs STREQUAL "" AND brew_writes EQUAL 0)
    string(APPEND failures "\n  no line writes CLANG_TIDY=${brew_tool} to $GITHUB_ENV, the tool of the Homebrew legs "
                           "(${brew_text})")
endif()
# An env: that sets CLANG_TIDY wins over $GITHUB_ENV in the steps that it covers.
foreach(line IN LISTS yaml_lines)
    if(line MATCHES "(^|[^A-Za-z0-9_])CLANG_TIDY[\"']?[ \t]*:")
        shown(text "${line}")
        string(APPEND failures "\n  an env: sets CLANG_TIDY, which the steps that it covers read in place of what was written to "
                               "$GITHUB_ENV:\n      ${text}")
    endif()
endforeach()

# ── the configure and the run ────────────────────────────────────────────────
if(configures EQUAL 0)
    string(APPEND failures "\n  no cmake command of the workflow configures a tree, so no leg turns the gate on")
endif()
if(ctests EQUAL 0)
    string(APPEND failures "\n  the workflow never runs ctest")
elseif(runs EQUAL 0)
    string(APPEND failures "\n  every ctest command only lists tests or runs none (-N, --show-only, --print-labels, --version, --help, "
                           "--list-presets, a script or a dashboard): none runs them")
endif()

# ── what lets a run pass by failing ──────────────────────────────────────────
foreach(line IN LISTS code_lines)
    shown(text "${line}")
    if(line MATCHES "continue-on-error")
        string(APPEND failures "\n  the workflow says continue-on-error, and a step that cannot fail gates nothing:\n      ${text}")
    endif()
    if(line MATCHES "[|][|][ \t]*(true|:)")
        string(APPEND failures "\n  a line says '|| true' or '|| :', and a command that cannot fail gates nothing:\n      ${text}")
    endif()
    if(line MATCHES "CTEST_NO_TESTS_ACTION")
        string(APPEND failures "\n  a line names CTEST_NO_TESTS_ACTION, which can make a ctest that selects no test pass in place of "
                               "the test preset's noTestsAction:\n      ${text}")
    endif()
endforeach()

# ── the legs ─────────────────────────────────────────────────────────────────
key_values(runs-on runners)
list(LENGTH runners runner_count)
if(runner_count EQUAL 0)
    string(APPEND failures "\n  the workflow has no runs-on")
endif()
foreach(runner IN LISTS runners)
    if(NOT runner MATCHES "^\\$\\{\\{ *matrix\\.os *\\}\\}$")
        shown(runner_text "${runner}")
        string(APPEND failures "\n  a job runs on '${runner_text}', not on its leg's runner, \${{ matrix.os }}")
    endif()
endforeach()

key_values(os oses)
key_values(preset matrix_presets)
list(LENGTH oses os_count)
list(LENGTH matrix_presets preset_count)
set(matrix_legs "")
if(os_count EQUAL 0 AND preset_count EQUAL 0)
    string(APPEND failures "\n  the matrix has no leg: no line says os: or preset:")
elseif(NOT os_count EQUAL preset_count)
    string(APPEND failures "\n  the matrix has ${os_count} 'os:' lines and ${preset_count} 'preset:' lines, and a leg has one of each")
else()
    math(EXPR last "${os_count} - 1")
    foreach(i RANGE ${last})
        list(GET oses ${i} os)
        list(GET matrix_presets ${i} preset)
        list(APPEND matrix_legs "${os}:${preset}")
    endforeach()
endif()
if(NOT matrix_legs STREQUAL "")
    foreach(leg IN LISTS legs)
        if(NOT leg IN_LIST matrix_legs)
            string(APPEND failures "\n  the matrix has no leg ${leg}, which LEGS names")
        endif()
    endforeach()
    set(seen "")
    foreach(leg IN LISTS matrix_legs)
        shown(leg_text "${leg}")
        if(leg IN_LIST seen)
            string(APPEND failures "\n  the matrix has the leg ${leg_text} twice, one too many")
        elseif(NOT leg IN_LIST legs)
            string(APPEND failures "\n  the matrix has the leg ${leg_text}, which LEGS does not name: one too many")
        endif()
        list(APPEND seen "${leg}")
    endforeach()
endif()

# Each preset of LEGS and of the matrix is a configure preset and a test preset. test_names is the test presets' names in their
# order, so that a name's place in it is its preset's index in testPresets; an unnamed one's is the ...-NOTFOUND of string(JSON).
set(presets "")
foreach(leg IN LISTS legs)
    string(REGEX REPLACE "^[^:]*:" "" preset "${leg}")
    list(APPEND presets "${preset}")
endforeach()
list(APPEND presets ${matrix_presets})
list(REMOVE_DUPLICATES presets)
file(READ "${SOURCE_DIR}/CMakePresets.json" presets_json)
set(test_names "")
foreach(section IN ITEMS configurePresets testPresets)
    string(JSON entries ERROR_VARIABLE problem LENGTH "${presets_json}" ${section})
    if(problem)
        string(APPEND failures "\n  CMakePresets.json has no ${section} (${problem})")
        continue()
    endif()
    set(names "")
    if(entries GREATER 0)
        math(EXPR last "${entries} - 1")
        foreach(i RANGE ${last})
            string(JSON name ERROR_VARIABLE problem GET "${presets_json}" ${section} ${i} name)
            list(APPEND names "${name}")
        endforeach()
    endif()
    if(section STREQUAL "testPresets")
        set(test_names "${names}")
    endif()
    foreach(preset IN LISTS presets)
        if(NOT preset IN_LIST names)
            shown(preset_text "${preset}")
            string(APPEND failures "\n  the preset '${preset_text}' is not the name of any of CMakePresets.json's ${section}")
        endif()
    endforeach()
endforeach()

# no_tests_action(<preset> <chain> <out>): the noTestsAction of the test preset <preset> as CMake resolves it: its execution's own,
# or else the first that a preset of its inherits resolves to, in their order. <chain> is the presets that inherit it on the way to
# it. Sets <out>, empty where no preset of the chain sets one; <out>_from, the preset that sets it; and <out>_problem, where a
# preset of the chain inherits one that is no test preset of CMakePresets.json, or one that inherits it, which CMake refuses.
function(no_tests_action preset chain out)
    set(${out} "" PARENT_SCOPE)
    set(${out}_from "" PARENT_SCOPE)
    set(${out}_problem "" PARENT_SCOPE)
    list(FIND chain "${preset}" seen)
    list(APPEND chain "${preset}")
    if(NOT seen EQUAL -1)
        string(REPLACE ";" " -> " chain_text "${chain}")
        set(${out}_problem "its inherits come back to '${preset}' (${chain_text}), which CMake refuses" PARENT_SCOPE)
        return()
    endif()
    list(FIND test_names "${preset}" index)
    if(index EQUAL -1)
        list(GET chain -2 child)
        string(CONCAT problem "'${child}' inherits '${preset}', and CMakePresets.json has no test preset of that name, "
                              "which CMake refuses (CMakeUserPresets.json aside)")
        set(${out}_problem "${problem}" PARENT_SCOPE)
        return()
    endif()
    set(action "")
    set(from "")
    string(JSON own ERROR_VARIABLE unset GET "${presets_json}" testPresets ${index} execution noTestsAction)
    if(NOT unset)
        set(action "${own}")
        set(from "${preset}")
    endif()
    set(parents "")
    string(JSON kind ERROR_VARIABLE none TYPE "${presets_json}" testPresets ${index} inherits)
    if(kind STREQUAL "STRING")
        string(JSON parents GET "${presets_json}" testPresets ${index} inherits)
    elseif(kind STREQUAL "ARRAY")
        string(JSON count LENGTH "${presets_json}" testPresets ${index} inherits)
        if(count GREATER 0)
            math(EXPR last "${count} - 1")
            foreach(i RANGE ${last})
                string(JSON parent GET "${presets_json}" testPresets ${index} inherits ${i})
                list(APPEND parents "${parent}")
            endforeach()
        endif()
    endif()
    foreach(parent IN LISTS parents)
        no_tests_action("${parent}" "${chain}" inherited)
        if(NOT inherited_problem STREQUAL "")
            set(${out}_problem "${inherited_problem}" PARENT_SCOPE)
            return()
        endif()
        if(from STREQUAL "" AND NOT inherited_from STREQUAL "")
            set(action "${inherited}")
            set(from "${inherited_from}")
        endif()
    endforeach()
    set(${out} "${action}" PARENT_SCOPE)
    set(${out}_from "${from}" PARENT_SCOPE)
endfunction()

# A leg whose gate is off selects no test, so each leg's test preset makes a run that selects none fail, or every run of the tests
# does with --no-tests=error.
foreach(preset IN LISTS presets)
    if(NOT preset IN_LIST test_names)
        continue()
    endif()
    no_tests_action("${preset}" "" action)
    shown(preset_text "${preset}")
    if(NOT action_problem STREQUAL "")
        string(APPEND failures "\n  the test preset '${preset_text}' cannot be read through its inherits: ${action_problem}")
    elseif(NOT action STREQUAL "error" AND failing_empty_runs LESS runs)
        if(action_from STREQUAL "")
            set(action_text "no preset of its inherits sets noTestsAction")
        else()
            set(action_text "its noTestsAction is '${action}', set by '${action_from}'")
        endif()
        string(APPEND failures "\n  the test preset '${preset_text}' lets a run that selects no test pass (${action_text}), so that a "
                               "leg whose gate is off passes: set \"noTestsAction\": \"error\" in the execution of it or of a "
                               "preset that it inherits, or pass --no-tests=error to every ctest command that runs the tests "
                               "(${failing_empty_runs} of ${runs} do)")
    endif()
endforeach()

# Every --preset is the matrix's, as a word of its own, in quotes or not, so that what is configured is what is tested.
set(preset_uses 0)
foreach(line IN LISTS code_lines)
    string(REGEX MATCHALL "--preset" uses "${line}")
    string(REGEX MATCHALL "--preset([ \t]+|=)(${matrix_preset}|\"${matrix_preset}\"|'${matrix_preset}')([ \t]|$)" matrix_uses
           "${line}")
    list(LENGTH uses use_count)
    list(LENGTH matrix_uses matrix_use_count)
    math(EXPR preset_uses "${preset_uses} + ${use_count}")
    if(NOT use_count EQUAL matrix_use_count)
        shown(text "${line}")
        string(APPEND failures "\n  a --preset argument is not the matrix's preset, \${{ matrix.preset }}:\n      ${text}")
    endif()
endforeach()
if(preset_uses EQUAL 0)
    string(APPEND failures "\n  the workflow never says --preset")
endif()

if(NOT failures STREQUAL "")
    message(FATAL_ERROR "the clang-tidy workflow ${SOURCE_DIR}/${WORKFLOW} is wrong:${failures}")
endif()
list(LENGTH legs leg_count)
set(leg_word legs)
if(leg_count EQUAL 1)
    set(leg_word leg)
endif()
string(REPLACE ";" ", " legs_text "${legs}")
set(with_text "")
if(NOT configure_with STREQUAL "")
    string(REPLACE ";" " " with_text "${configure_with}")
    set(with_text " and ${with_text}")
endif()
set(ctest_word "ctest commands")
if(ctests EQUAL 1)
    set(ctest_word "ctest command")
endif()
set(run_word run)
if(runs EQUAL 1)
    set(run_word runs)
endif()
message(STATUS "the clang-tidy workflow runs LLVM ${MAJOR} on ${leg_count} ${leg_word} (${legs_text}) of a matrix that holds include: "
               "alone, with the gate on${with_text}; its ${ctests} ${ctest_word} test the matrix's preset and select only "
               "clang_tidy_ tests, and ${runs} of them ${run_word} them, each a command of its own after no exit or exec, which "
               "fails where it selects no test, in a step with no if:, no compound command and no here-document, which bash runs "
               "with -e; the job has no if:, no line says continue-on-error, || true, || : or CTEST_NO_TESTS_ACTION, and no "
               "command turns -e off or sets a trap")
