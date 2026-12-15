// =============================================================================
// build-tools — CMake modules and check scripts that C++ projects share
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// canary_dep.hpp — the header of the clang-tidy gate's canaries whose defect clang-tidy must not report.
//
// build_tools_add_clang_tidy_tests lays it at _deps/canary-src/tests/ below the build tree, where a fetched dependency's tests
// sit. A header filter that admits a project's tests admits that path, so only ExcludeHeaderFilterRegex: '/_deps/' of
// .clang-tidy keeps its defect out: clang_tidy_canary_dependency_header fails where it is reported. See canary.cpp.

#pragma once

#include <cstddef>
#include <string>

// The defect of canary_own.hpp, performance-unnecessary-value-param, which must not be reported here.
inline std::size_t canary_dep_size(std::string s) { return s.size(); }
