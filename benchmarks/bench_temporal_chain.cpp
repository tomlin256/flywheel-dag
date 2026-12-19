// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

#include "flywheel/dag_aad.hpp"

#include <chrono>
#include <exception>
#include <iostream>

int main() try {
    using namespace dag;
    for (const int length : {128, 256}) {
        auto x = Input<double>::make("x", 0.0);
        NodePtr root = x;
        for (int i = 0; i < length; ++i)
            root = ops::NegateNode<double>::make("negate", root);
        auto temporal = aad::TemporalTangentNode::make("chain", {root}, {{x, 1.0}});
        EvalContext ctx;
        temporal->eval(ctx);
        constexpr int samples = 1000;
        double checksum = 0.0;
        const auto start = std::chrono::steady_clock::now();
        for (int i = 1; i <= samples; ++i) {
            x->set(static_cast<double>(i));
            const ValuePtr result = temporal->eval(ctx);
            checksum += get_value<std::vector<double>>(result).front();
        }
        const auto elapsed = std::chrono::steady_clock::now() - start;
        std::cout << length << " ops: "
                  << std::chrono::duration<double, std::nano>(elapsed).count() / samples
                  << " ns/sample, checksum " << checksum << '\n';
    }
} catch (const std::exception& e) {
    std::cerr << "bench_temporal_chain: " << e.what() << '\n';
    return 1;
}
