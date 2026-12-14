# check_workflow_options.cmake — no workflow of a checkout, nor a local action that one uses, names an option that the project's
# default alone sets; and, where GitHub Actions runs it, the project's tree has each such option on.
#
# Run by a project's ctest as
#
#   cmake -DSOURCE_DIR=<dir> -DOPTIONS=<name>;... [-DBINARY_DIR=<tree>] -P check_workflow_options.cmake
#
# An option of OPTIONS is one that CI leaves at the project's default, so that CI builds and tests what the default builds: a
# workflow that turns off the option that makes warnings errors runs a leg that a warning cannot fail. So no line of a workflow names
# one outside a comment. The check reads every workflow, a file directly in .github/workflows whose name ends in .yml or .yaml, and
# every local action that a file that it reads uses, and refuses each line that names an option of OPTIONS outside a comment, naming
# the file, the line, the option and the line's text less its comment, each run of white space in it made one space, every one in
# one run. It fails too when it finds no workflow, so that a moved directory cannot pass by reading nothing.
#
# A line names an option where the option's name stands in it as a whole word, in exact case: with no letter, digit or underscore
# just before or after it, but for the D of -D and the U of -U before it. So -DNAME=OFF, -UNAME, NAME: OFF and ${{ env.NAME }} name
# NAME, and NAME_X, MY_NAME, NAME2 and -DDNAME do not. That takes in more than the names that CMake reads, which is the safe side:
# -DNAME.OLD=ON sets the variable NAME.OLD, and is refused.
#
# A comment is one of YAML's, which YAML drops before anything else reads the file: a # at the start of a line's content or after a
# space or a tab, outside a quoted scalar and a block scalar, to the end of its line. All other text is code, the text of every
# scalar among it, a block scalar's (run: | and run: >) too. So a shell's comment in a run is code, since the check cannot know which
# shell runs it, and each takes a # for a letter in places of its own: bash after a \ that escapes a space or a line break, inside
# quotes, $'...' and a here-document; pwsh after a ` that escapes a space; and cmd everywhere. The check reads YAML so far as to find
# its comments, and where it does not follow the YAML, it reads a line as code:
#
#   - a block scalar's lines are read whole: after a header, | or > with its indicators where a node starts, every line that is blank
#     or more indented than the key whose value it is (than the tag or the anchor that starts the key, where one does), or than its
#     -, ? or :, which is never fewer lines than YAML gives the block;
#   - the rest of a line, and every line after it to the end of the file, is read whole from a quoted scalar or a flow collection
#     ([ ] or { }) that does not close on its line, a block scalar's header whose key the check cannot find, a tab that indents a
#     node, and text that is not a comment after a block scalar's header or a document's end (...), or after a node where it is
#     not a key's colon, nor in a flow collection a , or a close;
#   - any other line is read as YAML, on its own. A quote opens a quoted scalar only where a node starts: at the start of the line's
#     content, or after an indicator (-, ? or :), a key's colon, a tag or an anchor, or [, { or , in a flow collection; elsewhere it
#     is a letter, as in the plain scalar it's. A quoted scalar runs to its close: ' to a ' that no ' doubles, " to a " that no \
#     escapes; a # in it is a letter. So is a # after a character other than a space or a tab, as in a#b. A plain scalar's next
#     line is read as a line of its own, which finds in it no comment that YAML does not find.
#
# A line that is read whole names an option where its name stands anywhere in it, a comment included. Lines end at a line feed, a
# carriage return or the two together, as YAML ends them, so that a file whose lines end in a lone CR is read line by line, and a
# byte order mark at the start of a file is passed over. A file that holds a NEL, a LS or a PS, which YAML 1.1 reads as a line break
# and YAML 1.2 does not, or a NUL byte, as a file in UTF-16 does, is refused unread, since the check cannot say which of its lines
# GitHub reads.
#
# A uses: key whose value starts with ./ names a local action, or a reusable workflow, by its path from the top of the checkout; any
# other value names an action or a workflow of another repository, or an image, which the check does not read. A reusable workflow,
# a workflow that the check reads, is read once, as a workflow. A local action is read as a workflow is, from the action.yml and the
# action.yaml of its directory, each that is there, and so is each local action that it uses, each file once. A local uses: is
# refused, naming its line, where its directory holds neither file, or its path is not there as it is spelled, or is a file other
# than a workflow that the check reads, or holds .. or a character other than a letter, a digit, ., _, - and /. So is a uses: whose
# value the check does not read: one that is not a plain or a quoted scalar on the key's line, one in double quotes that holds a \,
# an escape, one that starts with . and not ./, and a local one that the next line, more indented than its key, may go on. A key
# counts in any case, and so does one that may stand for uses: a key in double quotes that holds a \, an alias, and the key of a :
# that starts a node, which is empty or on a line above. A line that is read whole to the end of the file and holds the word uses
# is refused too, since the check cannot say whether it is a key; a block scalar's lines are text, in which no key stands. The
# Dockerfile, script or program that an action runs is not read.
#
# A run of GitHub Actions can turn an option off without naming it on a line: through a repository variable or an input
# (${{ vars.X }}), a cache file given with -C, a preset, a script that a step runs, or the name spelled otherwise: with escapes,
# YAML's or a shell's, put together by an expression or from a shell's variables, or split across lines by a \. BINARY_DIR, where it
# is given, names the project's tree in the run that runs the check: its CMakeCache.txt has an entry for each option of OPTIONS, and
# where the environment's GITHUB_ACTIONS is true, in lower case, as GitHub sets it in every run, each is true, as if(<variable>)
# reads a value, which is how build_tools_get_warning_flags reads its <as-errors>. OPTIONS are then options on by default, which no
# workflow turns off. An entry is read as CMake reads its cache: the last line that is <name>:<type>=<value>,
# "<name>":<type>=<value>, <name>=<value> or "<name>"=<value>, after its white space, or from its first character where it is just
# after a help line (one that starts with //), its value less the white space after it where it holds more than white space, and
# less the single quotes around it. A BINARY_DIR that holds no CMakeCache.txt, or whose cache has no entry for an option, is refused
# in any environment, so that a project that registers the check wrongly finds out on its own host.
#
# A name is matched as GitHub matches it, or so as to refuse more. .github, workflows and each directory of a local action's path
# are found in a listing of the directory above, which spells each name as the file system holds it, so that a name in another case
# is not taken for it where the file system ignores case; so are action.yml and action.yaml. A workflow's extension is matched in
# any case, .yml, .YAML or .Yml, so that no workflow that GitHub might run goes unread. A checkout so gets one verdict on every
# system.
#
# SOURCE_DIR is a parameter so that a hand-made change can be made to a scratch copy of a project and must fail here.

cmake_minimum_required(VERSION 4.0)

set(usage "usage: cmake -DSOURCE_DIR=<dir> -DOPTIONS=<name>;... [-DBINARY_DIR=<tree>] -P check_workflow_options.cmake")
if("${SOURCE_DIR}" STREQUAL "")
    message(FATAL_ERROR "SOURCE_DIR is not set\n${usage}")
endif()
if("${OPTIONS}" STREQUAL "")
    message(FATAL_ERROR "OPTIONS is not set: it names the options that no workflow may name\n${usage}")
endif()
set(bad "")
foreach(option IN LISTS OPTIONS)
    if(NOT option MATCHES "^[A-Za-z0-9_]+$")
        string(APPEND bad " '${option}'")
    endif()
endforeach()
if(NOT bad STREQUAL "")
    message(FATAL_ERROR "OPTIONS is '${OPTIONS}', and an entry of it is an option's name, of letters, digits and underscores, "
                        "which these are not:${bad}\n${usage}")
endif()
if(NOT IS_DIRECTORY "${SOURCE_DIR}")
    message(FATAL_ERROR "SOURCE_DIR ${SOURCE_DIR} is not a directory\n${usage}")
endif()
# The files are named relative to it, which takes an absolute path.
get_filename_component(source "${SOURCE_DIR}" ABSOLUTE)
set(options ${OPTIONS})
list(REMOVE_DUPLICATES options)
string(JOIN ", " options_text ${options})

# A name stands as a whole word: after the start of the line, a character of no name, or -D or -U, and before a character of no name
# or the end of the line.
set(before "(^|[^A-Za-z0-9_]|-[DU])")
set(after "([^A-Za-z0-9_]|$)")
string(JOIN "|" names ${options})
set(any_option "${before}(${names})${after}")
# The word uses, in any case, in a line that the check does not read as YAML.
set(uses_word "(^|[^A-Za-z0-9_-])[Uu][Ss][Ee][Ss]([^A-Za-z0-9_-]|$)")

# ── the tree ─────────────────────────────────────────────────────────────────
# value_<option>, the value of each option's entry in the tree's cache, read as CMake reads it.
set(tree "")
if(DEFINED BINARY_DIR)
    if("${BINARY_DIR}" STREQUAL "")
        message(FATAL_ERROR "BINARY_DIR is empty: name the project's tree, or leave BINARY_DIR out\n${usage}")
    endif()
    get_filename_component(tree "${BINARY_DIR}" ABSOLUTE)
    if(NOT EXISTS "${tree}/CMakeCache.txt" OR IS_DIRECTORY "${tree}/CMakeCache.txt")
        message(FATAL_ERROR "BINARY_DIR ${BINARY_DIR} is not a tree: it holds no CMakeCache.txt. Name the project's own tree, the "
                            "one that its ctest runs in\n${usage}")
    endif()
    file(READ "${tree}/CMakeCache.txt" cache)
    # CMake reads its cache line by line: a help line, one that starts with //, and the line after it from its first character, and
    # any other line after its white space. A blank line and one that starts with # hold no entry.
    set(rest "${cache}\n")
    set(help FALSE)
    while(rest MATCHES "^([^\n]*)\n")
        set(line "${CMAKE_MATCH_1}")
        string(LENGTH "${CMAKE_MATCH_0}" length)
        string(SUBSTRING "${rest}" ${length} -1 rest)
        if(NOT help)
            string(REGEX MATCH "[^\t\r ].*" line "${line}")
        endif()
        if(line MATCHES "^//")
            set(help TRUE)
            continue()
        endif()
        set(help FALSE)
        foreach(option IN LISTS options)
            if(line MATCHES "^(${option}|\"${option}\")(:[^=]*)?=(.*)$")
                set(raw "${CMAKE_MATCH_3}")
                if(raw MATCHES "^(.*[^\r\t ])[\r\t ]*$")
                    set(raw "${CMAKE_MATCH_1}")
                endif()
                if(raw MATCHES "^'(.*)'$")
                    set(raw "${CMAKE_MATCH_1}")
                endif()
                set(value_${option} "${raw}")
                set(entry_${option} TRUE)
            endif()
        endforeach()
    endwhile()
    set(missing "")
    foreach(option IN LISTS options)
        if(NOT entry_${option})
            string(APPEND missing " ${option}")
        endif()
    endforeach()
    if(NOT missing STREQUAL "")
        message(FATAL_ERROR "the cache of ${tree} has no entry for${missing}: BINARY_DIR names the project's own tree, whose cache "
                            "holds each option of OPTIONS\n${usage}")
    endif()
endif()

# ── the workflows ────────────────────────────────────────────────────────────
# Each directory is found in a listing of the one above it, which spells its name as the file system holds it.
set(workflows "")
file(GLOB top RELATIVE "${source}" "${source}/*")
if(".github" IN_LIST top)
    file(GLOB github RELATIVE "${source}/.github" "${source}/.github/*")
    if("workflows" IN_LIST github)
        file(GLOB workflows LIST_DIRECTORIES false RELATIVE "${source}" "${source}/.github/workflows/*")
        list(FILTER workflows INCLUDE REGEX "\\.([Yy][Mm][Ll]|[Yy][Aa][Mm][Ll])$")
        list(SORT workflows)
    endif()
endif()
list(LENGTH workflows count)
if(count EQUAL 0)
    message(FATAL_ERROR "found no workflow, a .yml or .yaml file directly in .github/workflows, in ${source}: a check of the "
                        "workflows that reads none holds nothing")
endif()

# ── reading YAML ─────────────────────────────────────────────────────────────
# A file is read a line at a time, in a state that each line passes to the next: ctx, node for a line that is read as YAML, block
# for a line of a block scalar, and whole for each line after one whose YAML the check does not follow; parent, the column at which
# the node whose value the block scalar is starts (a key, or the tag or the anchor before it, or a -, ? or :), or -1 for a
# document's root; pending, that column for a value that starts on a later line, or none; and follow, the column of a uses: key
# whose local plain scalar a more indented line may go on, or none.

# take(<variable>): moves the text that <variable> holds from the front of rest to the end of code, and col past it.
macro(take variable)
    string(LENGTH "${${variable}}" taken)
    string(APPEND code "${${variable}}")
    string(SUBSTRING "${rest}" ${taken} -1 rest)
    math(EXPR col "${col} + ${taken}")
endmacro()

# unread(): the rest of the line is text whose YAML the check does not follow. It is code, the word uses in it is marked word, and
# each line after it is read whole.
macro(unread)
    string(APPEND code "${rest}")
    if(rest MATCHES "${uses_word}")
        list(APPEND uses "word")
    endif()
    set(rest "")
    set(open "whole")
endmacro()

# not_scalar(): a node starts that is not a scalar: where it is the value of a uses: key, one that the check does not read, marked
# value.
macro(not_scalar)
    if(want)
        list(APPEND uses "value")
        set(want FALSE)
    endif()
endmacro()

# resolve(): the scalar is the value of a uses: key: onto uses as itself where it is a local path that the check reads, as value
# where the check does not read it, and not at all where it names an action of another repository or an image. It leaves the
# local path in used, or nothing.
macro(resolve)
    string(STRIP "${scalar}" used)
    if(known AND used MATCHES "^\\./[A-Za-z0-9._/-]*$")
        list(APPEND uses "${used}")
    else()
        if(NOT known OR used MATCHES "^\\.")
            list(APPEND uses "value")
        endif()
        set(used "")
    endif()
    set(have FALSE)
endmacro()

# quote(): reads the quoted scalar at the front of rest into scalar, as it stands between the quotes, with known false where it is
# in double quotes and holds a \, an escape. A ' that a ' doubles stays doubled, since a ' stands in no uses and in no local path
# that the check follows. One that does not close on its line leaves each line after it to be read whole.
macro(quote)
    string(SUBSTRING "${rest}" 0 1 mark)
    if(mark STREQUAL "'")
        string(REGEX MATCH "^'([^']|'')*" token "${rest}")
    else()
        string(REGEX MATCH "^\"([^\"\\\\]|\\\\.)*" token "${rest}")
    endif()
    take(token)
    string(SUBSTRING "${token}" 1 -1 scalar)
    string(SUBSTRING "${rest}" 0 1 next)
    if(next STREQUAL mark)
        take(next)
        set(known TRUE)
        if(mark STREQUAL "\"" AND scalar MATCHES "\\\\")
            set(known FALSE)                # an escape, which the check does not read
        endif()
        set(where "after")
    else()
        unread()
    endif()
endmacro()

# plain(): reads the plain scalar at the front of rest into scalar: to a colon that white space, the end of the line or, in a flow
# collection, one of ] , { } [ follows, which makes it a key; to white space that a # or the end of the line follows; or, in a flow
# collection, to one of ] , { } [.
macro(plain)
    set(scalar "")
    set(known TRUE)
    while(TRUE)
        if(rest MATCHES "^${letters}")
            set(token "${CMAKE_MATCH_0}")
        elseif(rest MATCHES "^${colon}" OR rest MATCHES "^${space}")
            string(REGEX MATCH "^[ \t]*:?" token "${rest}")
        else()
            break()
        endif()
        take(token)
        string(APPEND scalar "${token}")
    endwhile()
    set(where "after")
endmacro()

# read_line(<line>): reads one line in the state that ctx, parent, pending and follow hold. Sets in the caller's scope code, the line
# less its comment; uses, an entry for each uses: of the line, its local path or the mark of one that the check does not follow:
# value for a value that it does not read, next for a line that may go on the local value of one above it, and word for the word
# uses in a line that it reads whole to the end of the file; and the state for the next line.
function(read_line line)
    set(code "")
    set(uses "")
    string(REGEX MATCH "^ *" spaces "${line}")
    string(LENGTH "${spaces}" indent)
    if(ctx STREQUAL "whole")
        set(code "${line}")
        if(line MATCHES "${uses_word}")
            set(uses "word")
        endif()
        return(PROPAGATE code uses)
    endif()
    if(ctx STREQUAL "block")
        if(line MATCHES "^[ \t]*$" OR indent GREATER parent)
            set(code "${line}")
            return(PROPAGATE code uses)
        endif()
        set(ctx "node")
    endif()
    string(SUBSTRING "${line}" ${indent} -1 rest)
    if(rest MATCHES "^\t*(#|$)")
        return(PROPAGATE code uses ctx)     # a comment or a blank line, across which pending and follow hold
    endif()
    if(NOT follow STREQUAL "none" AND indent GREATER follow)
        list(APPEND uses "next")
    endif()
    set(follow "none")
    # The column of the key, - or ? whose value a node of the line is, until an indicator or a key on the line says otherwise.
    set(node_parent "unknown")
    if(NOT pending STREQUAL "none" AND indent GREATER pending)
        set(node_parent ${pending})
    endif()
    set(pending "none")
    set(code "${spaces}")
    set(col ${indent})
    set(open "")                            # block or whole, where the line opens one for the lines after it
    set(where "start")                      # start where a node may start, after after one, header after a header or a ...
    set(spaced TRUE)                        # whether what is before rest ends in white space, as the start of a line does
    set(depth 0)                            # how many flow collections are open
    set(props FALSE)                        # whether a tag or an anchor starts the node
    set(key_col ${col})                     # the column at which the node before rest starts, its key's if a colon follows it
    set(scalar "")                          # that node's text, where it is a scalar
    set(known TRUE)                         # whether scalar is that text as YAML reads it
    set(want FALSE)                         # whether the node that starts next is the value of a uses: key
    set(have FALSE)                         # whether scalar is the value of a uses: key, unless a colon follows it
    set(used "")
    if(rest MATCHES "^\t")
        unread()                            # a tab that indents a node, which YAML does not allow
    elseif(indent EQUAL 0 AND rest MATCHES "^(---|\\.\\.\\.)([ \t]|$)")
        set(token "${CMAKE_MATCH_1}")
        take(token)
        set(node_parent -1)
        if(token STREQUAL "...")
            set(where "header")
        endif()
    endif()
    while(NOT rest STREQUAL "")
        if(rest MATCHES "^[ \t]+")
            set(token "${CMAKE_MATCH_0}")
            take(token)
            set(spaced TRUE)
            continue()
        endif()
        if(spaced AND rest MATCHES "^#")
            break()                         # a comment, to the end of the line
        endif()
        set(spaced FALSE)
        # A plain scalar's run of letters, a colon in it and white space in it; the name of a tag, an anchor or an alias.
        if(depth EQUAL 0)
            set(letters "[^ \t:]+")
            set(colon ":[^ \t]")
            set(space "[ \t]+([^ \t#:]|:[^ \t])")
            set(name "[^ \t]*")
        else()
            set(letters "[^] \t:,{}[]+")
            set(colon ":[^] \t,{}[]")
            set(space "[ \t]+([^] \t#:,{}[]|:[^] \t,{}[])")
            set(name "[^] \t,{}[]*")
        endif()
        if(where STREQUAL "start")
            if((depth EQUAL 0 AND rest MATCHES "^[-?:]([ \t]|$)") OR (depth GREATER 0 AND rest MATCHES "^[?:]([] \t,{}[]|$)"))
                not_scalar()
                set(props FALSE)
                if(depth EQUAL 0)
                    set(node_parent ${col})
                endif()
                string(SUBSTRING "${rest}" 0 1 token)
                take(token)
                if(token STREQUAL ":")
                    set(want TRUE)          # a value whose key is empty or on a line above, which may be uses
                endif()
            elseif(depth GREATER 0 AND rest MATCHES "^[],}]")
                set(where "after")          # an empty node, which closes as any node does
            elseif(rest MATCHES "^[!&]${name}")
                not_scalar()
                if(depth EQUAL 0 AND NOT props)
                    set(key_col ${col})
                endif()
                set(props TRUE)
                set(token "${CMAKE_MATCH_0}")
                take(token)
            elseif(depth EQUAL 0 AND rest MATCHES "^[|>][0-9+-]*")
                not_scalar()
                set(token "${CMAKE_MATCH_0}")
                take(token)
                if(node_parent STREQUAL "unknown")
                    set(open "whole")
                else()
                    set(open "block")
                    set(parent ${node_parent})
                endif()
                set(where "header")
            else()
                if(depth EQUAL 0 AND NOT props)
                    set(key_col ${col})
                endif()
                set(props FALSE)
                if(rest MATCHES "^[[{]")
                    not_scalar()
                    set(token "${CMAKE_MATCH_0}")
                    take(token)
                    math(EXPR depth "${depth} + 1")
                elseif(rest MATCHES "^\\*${name}")
                    set(token "${CMAKE_MATCH_0}")
                    take(token)
                    set(scalar "")
                    set(known FALSE)        # an alias, which may stand for any text
                    set(where "after")
                elseif(rest MATCHES "^[\"']")
                    quote()
                else()
                    plain()
                endif()
                if(want AND where STREQUAL "after")
                    set(want FALSE)
                    set(have TRUE)
                endif()
            endif()
        elseif(where STREQUAL "after")
            if((depth EQUAL 0 AND rest MATCHES "^:([ \t]|$)") OR (depth GREATER 0 AND rest MATCHES "^:"))
                # The node before is a key. One that may stand for uses is taken for it.
                if(have)
                    list(APPEND uses "value")
                    set(have FALSE)
                endif()
                string(TOLOWER "${scalar}" key)
                if(NOT known OR key STREQUAL "uses")
                    set(want TRUE)
                endif()
                if(depth EQUAL 0)
                    set(node_parent ${key_col})
                endif()
                set(token ":")
                take(token)
                set(where "start")
            elseif(depth GREATER 0 AND rest MATCHES "^[],}]")
                set(token "${CMAKE_MATCH_0}")
                if(have)
                    resolve()
                endif()
                take(token)
                if(token STREQUAL ",")
                    set(where "start")
                else()
                    math(EXPR depth "${depth} - 1")
                    set(scalar "")
                    set(known TRUE)         # a collection, which as a key is no uses
                endif()
            else()
                unread()
            endif()
        else()
            unread()                        # text after a block scalar's header or a document's end
        endif()
    endwhile()
    if(depth GREATER 0)
        set(open "whole")                   # a flow collection that does not close on its line
    endif()
    if(want)
        list(APPEND uses "value")           # a uses: key whose value is not on its line
    endif()
    if(have)
        resolve()
        if(NOT used STREQUAL "")
            set(follow ${node_parent})      # a more indented line may go on a plain scalar
        endif()
    endif()
    if(where STREQUAL "start" AND NOT node_parent STREQUAL "unknown")
        set(pending ${node_parent})
    endif()
    if(NOT open STREQUAL "")
        set(ctx "${open}")
    endif()
    return(PROPAGATE code uses ctx parent pending follow)
endfunction()

# local_action(<value>): for a uses: value ./<path>, sets action_files to the files that the check reads for it, the action.yml and
# the action.yaml of its directory, each that is there, as paths below the checkout, or to nothing where it is a workflow that the
# check reads; and action_why to why the check reads neither, or to nothing. Each name is found in a listing of the directory above.
function(local_action value)
    set(action_files "")
    set(action_why "")
    string(REPLACE "/" ";" parts "${value}")
    list(REMOVE_ITEM parts "" ".")
    if(".." IN_LIST parts)
        set(action_why "a path that holds .., which the check does not follow")
        return(PROPAGATE action_files action_why)
    endif()
    set(dir "${source}")
    set(here "")
    foreach(part IN LISTS parts)
        file(GLOB entries RELATIVE "${dir}" "${dir}/*")
        if(NOT part IN_LIST entries)
            set(action_why "the checkout has no ${here}${part}, spelled so")
            return(PROPAGATE action_files action_why)
        endif()
        set(dir "${dir}/${part}")
        string(APPEND here "${part}/")
    endforeach()
    string(REGEX REPLACE "/$" "" path "${here}")
    if(path IN_LIST workflows)
        return(PROPAGATE action_files action_why)
    endif()
    if(NOT IS_DIRECTORY "${dir}")
        set(action_why "${path} is a file, and no workflow that the check reads")
        return(PROPAGATE action_files action_why)
    endif()
    file(GLOB entries LIST_DIRECTORIES false RELATIVE "${dir}" "${dir}/*")
    foreach(name IN ITEMS action.yml action.yaml)
        if(name IN_LIST entries)
            list(APPEND action_files "${here}${name}")
        endif()
    endforeach()
    if(action_files STREQUAL "")
        set(action_why "./${path} holds no action.yml or action.yaml")
    endif()
    return(PROPAGATE action_files action_why)
endfunction()

# What read_line's marks of a uses: that the check does not follow say.
set(why_value "a value that the check does not read")
set(why_next "a line that may go on the local value of a uses: above it")
set(why_word "the word uses, in text that the check reads whole")

string(ASCII 194 133 nel)
string(ASCII 226 128 168 line_separator)
string(ASCII 226 128 169 paragraph_separator)
string(ASCII 239 187 191 byte_order_mark)

# read_file(<file>): reads <file>, a path below the checkout. Adds to problems each line of it that names an option outside a
# comment and each uses: of it that the check cannot follow, and to reads and actions each file of a local action that it uses and
# that is not in reads.
function(read_file file)
    file(READ "${source}/${file}" hex HEX)
    string(REGEX REPLACE "(..)" "\\1 " pairs "${hex}")
    string(FIND "${pairs}" "00 " at)
    if(NOT at EQUAL -1)
        string(APPEND problems "  ${file}: holds a NUL byte, as a file in UTF-16 does, and the check reads UTF-8 alone\n")
        return(PROPAGATE problems)
    endif()
    file(READ "${source}/${file}" text)
    foreach(name IN ITEMS nel line_separator paragraph_separator)
        string(FIND "${text}" "${${name}}" at)
        if(NOT at EQUAL -1)
            string(APPEND problems "  ${file}: holds a NEL, a LS or a PS, which YAML 1.1 reads as a line break and YAML 1.2 does "
                                   "not, so that the check cannot say which of its lines GitHub reads\n")
            return(PROPAGATE problems)
        endif()
    endforeach()
    string(FIND "${text}" "${byte_order_mark}" at)
    if(at EQUAL 0)
        string(SUBSTRING "${text}" 3 -1 text)
    endif()
    # file(READ) reads the file a line at a time, as CMake reads one, and drops the CR of each CR LF and a CR at the file's end; a
    # CR that is left is a line break of its own, as YAML reads one.
    string(REPLACE "\r" "\n" text "${text}")
    set(ctx "node")
    set(parent 0)
    set(pending "none")
    set(follow "none")
    # The lines one by one. The text is never made a list, so that a semicolon, a bracket or a backslash in it stays as it is.
    set(rest "${text}\n")
    set(number 0)
    while(NOT rest STREQUAL "")
        string(FIND "${rest}" "\n" at)
        string(SUBSTRING "${rest}" 0 ${at} line)
        math(EXPR at "${at} + 1")
        string(SUBSTRING "${rest}" ${at} -1 rest)
        math(EXPR number "${number} + 1")
        read_line("${line}")
        if(uses STREQUAL "" AND NOT code MATCHES "${any_option}")
            continue()
        endif()
        string(REGEX REPLACE "[ \t]+" " " shown "${code}")
        string(STRIP "${shown}" shown)
        foreach(option IN LISTS options)
            if(code MATCHES "${before}${option}${after}")
                string(APPEND problems "  ${file}:${number}: ${option}: ${shown}\n")
            endif()
        endforeach()
        foreach(value IN LISTS uses)
            if(value MATCHES "^\\./")
                local_action("${value}")
            else()
                set(action_files "")
                set(action_why "${why_${value}}")
            endif()
            if(NOT action_why STREQUAL "")
                string(APPEND problems "  ${file}:${number}: uses: ${action_why}: ${shown}\n")
            endif()
            foreach(found IN LISTS action_files)
                if(NOT found IN_LIST reads)
                    list(APPEND reads "${found}")
                    list(APPEND actions "${found}")
                endif()
            endforeach()
        endforeach()
    endwhile()
    return(PROPAGATE problems reads actions)
endfunction()

# ── each file ────────────────────────────────────────────────────────────────
# The workflows, then the files of the local actions that they use, and of those that these use, each once.
set(problems "")
set(reads ${workflows})
set(actions "")
set(index 0)
list(LENGTH reads total)
while(index LESS total)
    list(GET reads ${index} file)
    read_file("${file}")
    math(EXPR index "${index} + 1")
    list(LENGTH reads total)
endwhile()

# ── the tree's values ────────────────────────────────────────────────────────
set(in_actions FALSE)
if("$ENV{GITHUB_ACTIONS}" STREQUAL "true")
    set(in_actions TRUE)
endif()
set(off "")
if(NOT tree STREQUAL "" AND in_actions)
    foreach(option IN LISTS options)
        set(value "${value_${option}}")
        # The variable, not its value, is the condition, so that if() reads the value as it reads a project's option.
        if(NOT value)
            string(APPEND off "  ${option}: '${value}'\n")
        endif()
    endforeach()
endif()

set(report "")
if(NOT problems STREQUAL "")
    string(APPEND report "the workflows of ${source}, or the local actions that they use, name an option that only the project's "
                         "default may set (${options_text}) outside a comment, or hold what the check does not read:\n"
                         "${problems}"
                         "A line that names such an option can set it, as -D<option>=OFF does, and CI then builds and tests a "
                         "configuration other than the default's. Take the option out of the line, so that the default is the one "
                         "place that sets it; a comment of YAML's may name it, and a shell's comment in a run is the run's text. A "
                         "block scalar's lines are read whole, and so is each line after one whose YAML the check does not follow, "
                         "as after a quoted scalar or a flow collection that does not close on its line. A local action is followed "
                         "where its uses: is a plain or a quoted ./<path> on the key's line, to a directory that holds an "
                         "action.yml or an action.yaml.\n")
endif()
if(NOT off STREQUAL "")
    string(APPEND report "in this run of GitHub Actions, the tree ${tree} has off an option that only the project's default may "
                         "set:\n"
                         "${off}"
                         "A run can turn an option off without naming it on a line of a workflow: through a repository variable or "
                         "an input, a cache file given with -C, a preset, a script that a step runs, or the name spelled with "
                         "escapes. Find what sets it, and take it out.\n")
endif()
if(NOT report STREQUAL "")
    message(FATAL_ERROR "${report}")
endif()

set(names "")
foreach(workflow IN LISTS workflows)
    get_filename_component(base "${workflow}" NAME)
    list(APPEND names "${base}")
endforeach()
string(JOIN ", " names_text ${names})
set(workflows_word "workflows")
if(count EQUAL 1)
    set(workflows_word "workflow")
endif()
set(actions_text "")
list(LENGTH actions action_count)
if(action_count EQUAL 1)
    set(actions_text " and the 1 file of a local action (${actions})")
elseif(action_count GREATER 1)
    string(JOIN ", " joined ${actions})
    set(actions_text " and the ${action_count} files of local actions (${joined})")
endif()
set(tree_text "")
if(NOT tree STREQUAL "" AND in_actions)
    set(tree_text "; in this run of GitHub Actions, ${tree} has each on")
elseif(NOT tree STREQUAL "")
    set(tree_text "; ${tree} has an entry for each, whose value is read in GitHub Actions")
endif()
message(STATUS "workflow options: no line of the ${count} ${workflows_word} (${names_text})${actions_text} names ${options_text}, "
               "comments aside${tree_text}")
