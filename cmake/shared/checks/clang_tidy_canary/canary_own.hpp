// =============================================================================
// build-tools — CMake modules and check scripts that C++ projects share
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// canary_own.hpp — the header of the clang-tidy gate's canaries whose defect clang-tidy must report.
//
// build_tools_add_clang_tidy_tests lays it at include/<OWN_HEADER_DIR>/ below the build tree, the path of the project's own
// headers, which the header filter of .clang-tidy admits: clang_tidy_canary_own_header passes only where its defect is reported,
// as an error, at that path, and the same defect of canary_outside.hpp is not. See canary.cpp.

#pragma once

#include <cstddef>
#include <string>

// The string is copied for each call and only read: performance-unnecessary-value-param must be reported.
inline std::size_t canary_own_size(std::string s) { return s.size(); }
