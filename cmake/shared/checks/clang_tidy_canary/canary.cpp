// =============================================================================
// build-tools — CMake modules and check scripts that C++ projects share
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// canary.cpp — the unit of the clang-tidy gate's three canaries, which show that the gate bites.
//
// build_tools_add_clang_tidy_tests copies this file and the three headers beside it below the build tree, and each of its tests
// clang_tidy_canary_source, clang_tidy_canary_own_header and clang_tidy_canary_dependency_header runs clang-tidy on this file, with
// the project's .clang-tidy and a unit's arguments. The file is in no target and no compile database, so no unit's test meets it.
// What clang-tidy must report, each as an error, and what it must not:
//
//   - here, a string read after it was moved: bugprone-use-after-move must be reported;
//   - in canary_own.hpp, which the module lays at include/<OWN_HEADER_DIR>/, the path of the project's own headers, a string
//     taken by value and only read: performance-unnecessary-value-param must be reported;
//   - in canary_outside.hpp, which the module lays at outside/, below the tree and outside the project's own headers, the same
//     defect must not be reported: a header filter that admits it admits every header of the tree through a directory above the
//     tree, and then the own header's finding proves nothing;
//   - in canary_dep.hpp, which the module lays at _deps/canary-src/tests/, where a fetched dependency's tests sit, the same
//     defect must not be reported. A header filter that admits a project's tests admits that path, so only the exclusion of
//     /_deps/ keeps it out.
//
// Each header is included by its name alone, and found through the -I of its directory that the tests give. No run may report an
// error that is no finding, [clang-diagnostic-error], as a header that is not found is. Nothing links the unit, so it has no
// main(), which bugprone-exception-escape would report wherever a std::string is made in it.

#include "canary_dep.hpp"
#include "canary_outside.hpp"
#include "canary_own.hpp"

#include <cstddef>
#include <string>
#include <utility>

// s is read after it was moved: bugprone-use-after-move must be reported.
std::size_t canary_size() {
    std::string s = "x";
    std::string t = std::move(s);
    return s.size() + t.size() + canary_own_size("o") + canary_outside_size("u") + canary_dep_size("d");
}
