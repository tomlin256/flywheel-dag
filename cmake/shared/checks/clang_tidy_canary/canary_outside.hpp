// =============================================================================
// build-tools — CMake modules and check scripts that C++ projects share
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// canary_outside.hpp — the header of the clang-tidy gate's canaries that sits below the tree and outside the project's own headers.
//
// build_tools_add_clang_tidy_tests lays it at outside/ below the build tree, a directory that no header filter of a project's own
// names. Its defect is reported only where the filter admits the tree through a directory above it, as /tests/ does for a tree
// below a directory called tests: the filter then admits every header of the tree, and the own header's finding proves nothing, so
// clang_tidy_canary_own_header fails where this defect is reported. See canary.cpp.

#pragma once

#include <cstddef>
#include <string>

inline std::size_t canary_outside_size(std::string s) { return s.size(); } // reported only where the filter admits the whole tree
