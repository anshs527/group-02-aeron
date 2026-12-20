// Open-loop workload trader (issue #22, docs/experiments/workload.md). Sends a seeded command
// plan on its own schedule over the two client routes, independent of responses,
// then drains, cancels its remaining orders and reports the accounting.
#include "../local_trading/options.hpp"
#include "hft/service_metrics.hpp"
#include "hft/workload.hpp"
#include "hft_build/build_info.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sched.h>
#include <string>
#include <sys/utsname.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
using hft::workload::Runner;

class Timeline {
  public:
    explicit Timeline(const hft::workload::Spec& spec) {
        const auto duration = spec.warmup_ms + spec.measure_ms + spec.drain_ms;
        if (duration > 60'000)
            throw std::invalid_argument("timeline duration must not exceed 60 seconds");
        samples_.reserve(static_cast<std::size_t>(duration + 2));
    }

    void sample(const Runner& runner, Runner::TimePoint started, Runner::TimePoint now) {
        const auto ns = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(now - started).count());
        if (ns < next_ns_ || samples_.size() == samples_.capacity())
            return;
        next_ns_ = ns + 1'000'000;
        const auto& commands = runner.plan().commands;
        const auto due = std::upper_bound(
            commands.begin(), commands.end(), ns,
            [](auto time, const auto& command) { return time < command.scheduled; });
        const auto counts = runner.total();
        samples_.push_back({ns, static_cast<std::uint64_t>(due - commands.begin()), counts.sent,
                            counts.responses, counts.outstanding, counts.send_failed, counts.unsent,
                            counts.timed_out, counts.late_responses});
    }

    void write(const std::string& directory, Runner::TimePoint started) const {
        std::ofstream out(directory + "/timeline.csv");
        out << "elapsedNs,offered,sent,responses,outstanding,sendFailed,unsent,timedOut,"
               "lateResponses\n";
        for (const auto& s : samples_)
            out << s.elapsed << ',' << s.offered << ',' << s.sent << ',' << s.responses << ','
                << s.outstanding << ',' << s.failed << ',' << s.unsent << ',' << s.timed_out << ','
                << s.late << '\n';
        out.close();
        if (!out)
            throw std::runtime_error("could not write workload timeline");
        std::ofstream origin(directory + "/timeline-origin-ns.txt");
        origin << std::chrono::duration_cast<std::chrono::nanoseconds>(started.time_since_epoch())
                      .count()
               << '\n';
        origin.close();
        if (!origin)
            throw std::runtime_error("could not write workload timeline origin");
    }

  private:
    struct Sample {
        std::uint64_t elapsed, offered, sent, responses, outstanding, failed, unsent, timed_out,
            late;
    };
    std::vector<Sample> samples_;
    std::uint64_t next_ns_{};
};

std::string host_name() {
    std::array<char, 256> name{};
    if (::gethostname(name.data(), name.size() - 1) != 0)
        return "unknown";
    return name.data();
}

// Drains up to drain_cap events from each route, alternating which route is
// read first, then applies timeouts. Never publishes. Draining before each send
// keeps answer timestamps close to arrival even when one command produced
// several events or a stall left a backlog.
bool receive(Runner& runner, std::array<hft::TradingEndpoint*, 2>& routes, std::uint32_t& first,
             std::size_t cap) {
    const bool progress = hft::workload::drain_routes(
                              runner, static_cast<std::uint32_t>(routes.size()), first, cap,
                              [&](std::uint32_t route) { return routes[route - 1]->poll_event(); },
                              [] { return hft::Clock::now(); }) != 0;
    runner.tick(hft::Clock::now());
    return progress;
}

// First line of `path` starting with `prefix`, after the prefix and any ": ".
std::string read_field(const char* path, const std::string& prefix) {
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.starts_with(prefix))
            continue;
        auto value = line.substr(prefix.size());
        const auto start = value.find_first_not_of(" \t:");
        return start == std::string::npos ? "unavailable" : value.substr(start);
    }
    return "unavailable";
}

std::string cpu_affinity() {
    cpu_set_t set;
    CPU_ZERO(&set);
    if (::sched_getaffinity(0, sizeof(set), &set) != 0)
        return "unavailable";
    std::string out;
    constexpr std::size_t cpus = CPU_SETSIZE;
    for (std::size_t cpu = 0; cpu < cpus; ++cpu) {
        if (!CPU_ISSET(cpu, &set))
            continue;
        std::size_t last = cpu;
        while (last + 1 < cpus && CPU_ISSET(last + 1, &set))
            ++last;
        out += (out.empty() ? "" : ",") + std::to_string(cpu) +
               (last > cpu ? "-" + std::to_string(last) : "");
        cpu = last;
    }
    return out;
}

// Host, build and client configuration for the run record (docs/experiments/workload.md
// section 8.4). Read after the run: nothing here touches the measured loop.
std::vector<std::string> environment(const hft::local::Options& config) {
    std::vector<std::string> lines;
    const std::string build_type = hft::build_info::build_type;
    const std::string sanitizers = hft::build_info::sanitizers;
    const bool ci = std::getenv("CI") != nullptr || std::getenv("GITHUB_ACTIONS") != nullptr;
    if (build_type != "Release" || sanitizers != "none" || ci) {
        lines.push_back("runClass=functional-validation");
        lines.push_back("runClassNote=functional validation, not a benchmark: debug, sanitizer "
                        "or CI builds; no performance claim");
    } else {
        lines.push_back("runClass=uncontrolled-release");
        lines.push_back(
            "runClassNote=not a benchmark: no controlled hardware, isolation or "
            "repeated-trial protocol (docs/experiments/measurement.md); no performance claim");
    }
    lines.push_back("build.type=" + build_type);
    lines.push_back("build.sanitizers=" + sanitizers);
    lines.push_back(std::string("build.compiler=") + hft::build_info::compiler);
    lines.push_back(std::string("build.cmakeVersion=") + hft::build_info::cmake_version);
    lines.push_back(std::string("dependency.aeron=") + hft::build_info::aeron);
    lines.push_back(std::string("dependency.googletest=") + hft::build_info::googletest);
    lines.push_back(std::string("dependency.hdrHistogram=") + hft::build_info::hdr_histogram);
    lines.push_back(std::string("dependency.sbe=") + hft::build_info::sbe);
    lines.push_back(std::string("dependency.java=") + hft::build_info::java);
    for (const auto& [name, route] : {std::pair{"a", &config.a}, std::pair{"b", &config.b}}) {
        const std::string prefix = std::string("client.") + name + ".";
        lines.push_back(prefix + "commandChannel=" + route->command_channel);
        lines.push_back(prefix + "eventChannel=" + route->event_channel);
        lines.push_back(prefix + "commandStream=" + std::to_string(route->command_stream));
        lines.push_back(prefix + "eventStream=" + std::to_string(route->event_stream));
    }
    lines.push_back("client.startupTimeoutMs=" + std::to_string(config.a.startup_timeout.count()));
    lines.push_back("client.drainCap=" + std::to_string(config.drain_cap));
    lines.push_back("client.threads=1");
    lines.push_back(config.yield_when_idle ? "client.idle=yield" : "client.idle=spin");
    utsname uts{};
    if (::uname(&uts) == 0) {
        lines.push_back(std::string("os.kernel=") + uts.sysname + " " + uts.release);
        lines.push_back(std::string("os.machine=") + uts.machine);
    } else {
        lines.push_back("os.kernel=unavailable");
        lines.push_back("os.machine=unavailable");
    }
    lines.push_back("os.pretty=" + read_field("/etc/os-release", "PRETTY_NAME="));
    auto model = read_field("/proc/cpuinfo", "model name");
    if (model == "unavailable")
        model = read_field("/proc/cpuinfo", "CPU part");
    lines.push_back("cpu.model=" + model);
    lines.push_back("cpu.logical=" + std::to_string(std::thread::hardware_concurrency()));
    lines.push_back("cpu.affinity=" + cpu_affinity());
    lines.push_back("cpu.governor=" +
                    read_field("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", ""));
    lines.push_back("mem.total=" + read_field("/proc/meminfo", "MemTotal"));
    return lines;
}

void write_text(const std::string& path, const std::string& text) {
    std::ofstream out(path);
    out << text;
    if (!out.flush())
        throw std::runtime_error("cannot write " + path);
}

// One loop iteration: receive, then send at most one due command. A send that is
// not published within sendTimeoutMs or by the phase deadline is recorded as failed.
bool step(Runner& runner, std::array<hft::TradingEndpoint*, 2>& routes, std::uint32_t& first,
          std::size_t cap) {
    bool progress = receive(runner, routes, first, cap);
    const auto now = hft::Clock::now();
    if (const auto* command = runner.due(now)) {
        try {
            // `now` is the send attempt: the time the command was found due.
            routes[command->sender - 1]->send_command(command->command, runner.send_deadline(now));
            runner.mark_sent(now, hft::Clock::now());
        } catch (const std::runtime_error& error) {
            const bool timeout =
                std::string_view(error.what()).find("publication timeout") != std::string::npos;
            hft::metrics::add(hft::metrics::failures);
            runner.mark_send_failed(hft::Clock::now(), timeout);
        }
        progress = true;
    }
    return progress;
}
} // namespace

int main(int argc, char** argv) {
    hft::metrics::Writer metrics("workload_trader.v1");
    try {
        const auto config = hft::local::options(argc, argv, true);
        if (config.workload.empty())
            throw std::invalid_argument("workload_trader requires --workload");
        std::ifstream input(config.workload);
        if (!input)
            throw std::runtime_error("cannot open workload spec");
        const auto spec = hft::workload::parse_spec(input);
        if (spec.symbol_id != 1)
            throw std::invalid_argument("demo supports symbol 1");
        Runner runner(spec, hft::workload::generate(spec));
        std::optional<Timeline> timeline;
        if (const auto* mode = std::getenv("HFT_RESEARCH_TIMELINE");
            mode && std::string_view(mode) == "1") {
            if (config.results_dir.empty())
                throw std::invalid_argument("timeline requires --results-dir");
            timeline.emplace(spec);
        }
        std::signal(SIGINT, hft::local::stop);
        std::signal(SIGTERM, hft::local::stop);
        hft::TradingEndpoint a(config.a, hft::TradingRole::client, hft::ConnectionMode::deferred);
        hft::TradingEndpoint b(config.b, hft::TradingRole::client, hft::ConnectionMode::deferred);
        hft::local::wait_ready(a, b, hft::Clock::now() + config.a.startup_timeout);
        std::array<hft::TradingEndpoint*, 2> routes{&a, &b};
        std::uint32_t first = 0; // route read first on the next receive, alternating
        std::cout << "WORKLOAD READY name=" << spec.name << " seed=" << spec.seed
                  << " scheduled=" << runner.plan().commands.size()
                  << " planDigest=" << runner.plan().digest << std::endl;
        const auto started_at = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                    std::chrono::system_clock::now().time_since_epoch())
                                    .count();
        const auto started = hft::Clock::now();
        runner.start(started);
        if (timeline)
            timeline->sample(runner, started, started);
        // Warm-up and measurement, then the bounded drain.
        while (!hft::local::stopping && !runner.failed() && !runner.settled(hft::Clock::now())) {
            if (!step(runner, routes, first, config.drain_cap) && config.yield_when_idle)
                std::this_thread::yield();
            if (timeline)
                timeline->sample(runner, started, hft::Clock::now());
        }
        // Cleanup: cancel every order that may still rest, so the book ends empty.
        if (!hft::local::stopping && !runner.failed()) {
            runner.begin_cleanup(hft::Clock::now());
            while (!hft::local::stopping && !runner.failed() && !runner.cleanup_settled() &&
                   !runner.cleanup_expired(hft::Clock::now())) {
                if (!step(runner, routes, first, config.drain_cap) && config.yield_when_idle)
                    std::this_thread::yield();
            }
            runner.tick(hft::Clock::now());
            // Bounded, receive-only check for stray or duplicate events after the
            // last answer. Nothing is published here, even if cleanup expired.
            const auto until = hft::Clock::now() + std::chrono::milliseconds(100);
            while (!runner.failed() && hft::Clock::now() < until) {
                if (!receive(runner, routes, first, config.drain_cap) && config.yield_when_idle)
                    std::this_thread::yield();
            }
        }
        std::string failure;
        if (hft::local::stopping)
            failure = "interrupted";
        else if (runner.failed())
            failure = runner.diagnostic();
        else if (const auto invariants = runner.check_invariants(); !invariants.empty())
            failure = "invariant violated: " + invariants;
        else if (runner.total().outstanding != 0)
            failure = "commands still outstanding after drain";
        else if (!runner.cleanup_settled())
            failure = "cleanup incomplete: the exchange may still hold orders";
        std::cout << hft::workload::summary(runner);
        if (!config.metadata_out.empty() || !config.results_dir.empty()) {
            auto extra = environment(config);
            extra.push_back("commit=" + (config.commit.empty() ? "unknown" : config.commit));
            extra.push_back("commitDiffSha256=" +
                            (config.commit_diff.empty() ? "unknown" : config.commit_diff));
            extra.push_back("host=" + host_name());
            extra.push_back("startedAtUnixNs=" + std::to_string(started_at));
            extra.push_back("aCommandChannel=" + config.a.command_channel);
            extra.push_back("result=" + (failure.empty() ? std::string("ok") : failure));
            const auto text = hft::workload::metadata(runner, extra);
            if (!config.metadata_out.empty())
                write_text(config.metadata_out, text);
            if (!config.results_dir.empty()) {
                std::filesystem::create_directories(config.results_dir);
                write_text(config.results_dir + "/metadata.txt", text);
                hft::workload::write_histograms(runner, config.results_dir);
                if (timeline)
                    timeline->write(config.results_dir, started);
            }
        }
        if (!failure.empty())
            throw std::runtime_error(failure);
        const auto total = runner.total();
        std::cout << "WORKLOAD OK sent=" << total.sent << " events=" << runner.events()
                  << " planDigest=" << runner.plan().digest
                  << " responseDigest=" << runner.response_digest() << '\n';
        return 0;
    } catch (const std::exception& error) {
        hft::metrics::add(hft::metrics::failures);
        std::cerr << "WORKLOAD FAILED: " << error.what() << '\n';
        return 1;
    }
}
