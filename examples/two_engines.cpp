// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// two_engines.cpp — two engines, each with its own graph, wired to each other.
//
// A controller sets a rate on a worker and reads the worker's load back. Each
// is an engine of its own, and the two share one link, "worker-1": the
// controller exports `rate` and imports `load`, and the worker does the
// reverse. An edge crosses at a cycle boundary, so the loop controller →
// worker → controller is one cycle of each.
//
// Both engines run in this process, on this thread, over an in-process
// transport that delivers when it is pumped, so every step below is explicit
// and the output is the same on every run. In two processes each engine would
// call run() and a transport between them would deliver.
//
// Halfway through, the worker's end of the link goes and comes back. While it
// is gone the controller reads no load, not the last one, and its status node
// says so. The last line says whether the controller saw what this comment
// says it sees. The example doubles as a test, which matches that line.

#include <flywheel/dag.hpp>
#include <flywheel/dag_engine.hpp>
#include <flywheel/dag_remote.hpp>
#include <flywheel/dag_remote_transport.hpp>

#include <cstdio>
#include <exception>
#include <optional>
#include <string>
#include <vector>

int main() try {
    using namespace dag;

    const auto transport = remote::InProcessTransport::make();

    // ── The worker ───────────────────────────────────────────────────────────
    async::Engine worker;
    const auto workerEnd    = remote::Endpoint::make("worker", transport);
    const auto toController = workerEnd->link("worker-1");
    const auto rate = toController->input<double>("rate", 0.0);   // 0 while no controller is attached
    const auto load = ComputeNode<double, double>::make("load", {rate}, [](const double r) { return 3.0 * r; });
    toController->output<double>("load", load);
    worker.install(workerEnd);

    // ── The controller ───────────────────────────────────────────────────────
    async::Engine controller;
    const auto controllerEnd = remote::Endpoint::make("controller", transport);
    const auto toWorker      = controllerEnd->link("worker-1");
    const auto setRate = controller.makeInput<double>("rate", 2.0);
    toWorker->output<double>("rate", setRate);
    const auto workerLoad = toWorker->optionalInput<double>("load");   // nullopt while no worker is attached
    controller.install(controllerEnd);

    std::vector<std::string> seen;
    controller.addOutput<std::optional<double>>(workerLoad, [&](const std::optional<double>& value) {
        seen.push_back(value ? "load=" + std::to_string(static_cast<int>(*value)) : "no load");
        std::printf("cycle %2llu  controller: %s\n", static_cast<unsigned long long>(controller.cycleCount()),
                    seen.back().c_str());
    });
    controller.addOutput<remote::LinkStatus>(toWorker->statusNode(), [&](const remote::LinkStatus& status) {
        std::printf("cycle %2llu  controller: worker-1 is %s (attached %llu times)\n",
                    static_cast<unsigned long long>(controller.cycleCount()),
                    status.attached() ? "attached" : "absent", static_cast<unsigned long long>(status.attaches));
    });

    // One round: a cycle of each engine, with what each sent delivered before
    // the other's.
    const auto rounds = [&](const int count) {
        for (int i = 0; i < count; ++i) {
            controller.step();
            transport->pump();
            worker.step();
            transport->pump();
        }
    };

    rounds(4);                        // attach; the worker reports 3 × 0, then 3 × 2
    setRate->set(5.0);
    rounds(2);                        // 3 × 5
    transport->sever("worker-1");     // the worker's process goes away
    rounds(2);
    setRate->set(7.0);                // set while nobody is there
    rounds(1);
    transport->restore("worker-1");   // and comes back: it starts from the controller's current rate
    rounds(4);

    // At each attach the worker first reports the load of the rate it holds
    // while it has no controller, 0, and then the load of the controller's rate.
    const std::vector<std::string> expected{"no load", "load=0", "load=6",  "load=15",
                                            "no load", "load=0", "load=21"};
    if (seen == expected) std::printf("the controller saw every load, and none while the worker was away\n");
    return seen == expected ? 0 : 1;
} catch (const std::exception& e) {
    std::fprintf(stderr, "two_engines: %s\n", e.what());
    return 1;
}
