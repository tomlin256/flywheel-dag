// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

#pragma once
// dag_aad.hpp — all of the algorithmic differentiation, in one include
//
//   dag_aad_tape.hpp      Tape, adjoints, tangents, DifferentiableNode, Dual,
//                         GradientNode, TangentNode: derivatives at the values
//                         the graph holds. The rules are at the top of that file.
//   dag_aad_temporal.hpp  TemporalTangentNode: derivatives through the state of
//                         time-series nodes.
//
// The second includes dag_timeseries.hpp, and a unit compiles the time-series
// nodes and the state stores whether or not it uses them. A unit that needs no
// TemporalTangentNode builds in a fraction of the time with dag_aad_tape.hpp.

#include "dag_aad_tape.hpp"
#include "dag_aad_temporal.hpp"
