// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// two_processes.cpp — two engines in two processes, wired through a local socket.
//
// The controller and the worker of two_engines.cpp, each now a process of its
// own. The controller listens on a socket path and the worker connects to it;
// the link between them, "worker-1", and its edges are declared as they are in
// one process. Each engine is in run(), and each transport delivers from a
// thread of its own.
//
//     two_processes                  the controller, which starts the worker itself
//     two_processes worker <path>    the worker, for the controller at <path>
//
// The controller sets three rates, one after the other's load has come back,
// then a rate below zero, which the worker takes as its cue to end. Nothing
// waits on a clock: each step is a run() that an output callback stops, so the
// output is the same on every run. The last line says whether the controller
// read what this comment says it reads. The example doubles as a test, which
// matches that line.

#include <flywheel/dag.hpp>
#include <flywheel/dag_engine.hpp>
#include <flywheel/dag_remote.hpp>
#include <flywheel/dag_remote_local_socket.hpp>

#include <cstdio>
#include <exception>

#ifdef FLYWHEEL_DAG_HAS_LOCAL_SOCKET

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;   // POSIX leaves its declaration to the program

namespace {

using namespace dag;

remote::LocalSocketOptions options() {
    using namespace std::chrono_literals;
    remote::LocalSocketOptions o;
    o.retryInterval = 50ms;                              // how often an end that is down looks for its peer
    o.stallTimeout = remote::LocalSocketOptions::never;   // a peer may take as long as it likes to read
    return o;
}

// ── The worker's process ─────────────────────────────────────────────────────

int worker(const std::string& path) {
    const auto transport = remote::LocalSocketTransport::connect(path, options());
    async::Engine engine;
    const auto end = remote::Endpoint::make("worker", transport);
    const auto toController = end->link("worker-1");
    const auto rate = toController->input<double>("rate", 0.0);   // 0 while no controller is attached
    const auto load = ComputeNode<double, double>::make("load", {rate}, [](const double r) { return 3.0 * r; });
    toController->output<double>("load", load);
    engine.addOutput<double>(rate, [&](const double r) {
        if (r < 0.0) engine.stop();   // the controller's cue
    });
    engine.install(end);
    engine.run();
    return 0;
}

// ── The controller's process ─────────────────────────────────────────────────

/// The worker's process. One that has not been waited for is killed with its
/// owner, so a controller that fails leaves nothing running.
class Worker {
public:
    Worker(const std::string& self, const std::string& path) {
        std::string program = self;
        std::string role = "worker";
        std::string where = path;
        char* const arguments[] = {program.data(), role.data(), where.data(), nullptr};
        if (::posix_spawn(&pid_, program.c_str(), nullptr, nullptr, arguments, environ) != 0)
            throw std::runtime_error("cannot start the worker");
    }
    ~Worker() {
        if (pid_ <= 0) return;
        ::kill(pid_, SIGKILL);
        ::waitpid(pid_, nullptr, 0);
    }
    Worker(const Worker&) = delete;
    Worker& operator=(const Worker&) = delete;
    Worker(Worker&&) = delete;
    Worker& operator=(Worker&&) = delete;

    /// Waits for it to end. True if it ended itself, with status 0.
    bool endedWell() {
        int status = 0;
        const bool waited = ::waitpid(pid_, &status, 0) == pid_;
        pid_ = -1;
        return waited && WIFEXITED(status) && WEXITSTATUS(status) == 0;
    }

private:
    pid_t pid_ = -1;
};

/// A folder for the socket, removed at the end. Under /tmp: a socket's path is
/// at most 103 bytes on macOS, whose own temporary folder is long.
class SocketFolder {
public:
    SocketFolder() {
        std::string pattern = "/tmp/fwdl-example-XXXXXX";
        if (::mkdtemp(pattern.data()) == nullptr) throw std::runtime_error("cannot make a folder for the socket");
        dir_ = pattern;
    }
    ~SocketFolder() {
        std::error_code ignored;
        std::filesystem::remove_all(dir_, ignored);
    }
    SocketFolder(const SocketFolder&) = delete;
    SocketFolder& operator=(const SocketFolder&) = delete;
    SocketFolder(SocketFolder&&) = delete;
    SocketFolder& operator=(SocketFolder&&) = delete;

    std::string path() const { return (dir_ / "s").string(); }

private:
    std::filesystem::path dir_;
};

int controller(const std::string& self) {
    const SocketFolder folder;
    std::vector<std::string> seen;
    std::optional<Worker> process;
    {
        const auto transport = remote::LocalSocketTransport::listen(folder.path(), options());
        async::Engine engine;
        const auto end = remote::Endpoint::make("controller", transport);
        const auto toWorker = end->link("worker-1");
        const auto setRate = engine.makeInput<double>("rate", 2.0);
        toWorker->output<double>("rate", setRate);
        const auto workerLoad = toWorker->optionalInput<double>("load");   // nullopt while no worker is attached
        engine.install(end);

        // What the controller waits for, in turn: the load of the rate it set,
        // and at the end a worker that has gone.
        double awaited = 6.0;
        bool leaving = false;
        engine.addOutput<std::optional<double>>(workerLoad, [&](const std::optional<double>& value) {
            if (leaving || !value || *value != awaited) return;   // not there yet, or the load of an earlier rate
            seen.push_back("load=" + std::to_string(static_cast<int>(*value)));
            std::printf("controller: the worker reports %s\n", seen.back().c_str());
            engine.stop();
        });
        engine.addOutput<remote::LinkStatus>(toWorker->statusNode(), [&](const remote::LinkStatus& status) {
            if (!leaving || status.attached()) return;
            seen.emplace_back("gone");
            std::printf("controller: worker-1 has gone\n");
            engine.stop();
        });

        process.emplace(self, folder.path());
        engine.run();   // the worker attaches, reads the rate and answers 3 × 2
        for (const double next : {5.0, 7.0}) {
            setRate->set(next);
            awaited = 3.0 * next;
            engine.run();
        }
        leaving = true;
        setRate->set(-1.0);
        engine.run();   // until the worker's process has closed its end
    }
    const bool endedWell = process->endedWell();

    const std::vector<std::string> expected{"load=6", "load=15", "load=21", "gone"};
    const bool asExpected = endedWell && seen == expected;
    if (asExpected) std::printf("a worker in another process answered every rate, and then left\n");
    return asExpected ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) try {
    if (argc == 3 && std::string_view(argv[1]) == "worker") return worker(argv[2]);
    if (argc != 1) {
        std::fprintf(stderr, "usage: %s [worker <path>]\n", argv[0]);
        return 2;
    }
    return controller(argv[0]);
} catch (const std::exception& e) {
    std::fprintf(stderr, "two_processes: %s\n", e.what());
    return 1;
}

#else  // no local sockets here

int main() {
    std::printf("two_processes: this platform has no Unix domain sockets, so no LocalSocketTransport\n");
    return 0;
}

#endif
