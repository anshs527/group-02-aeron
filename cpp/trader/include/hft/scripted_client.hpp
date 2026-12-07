#pragma once

#include "hft/protocol.hpp"

#include <chrono>
#include <cstddef>
#include <istream>
#include <string>
#include <vector>

namespace hft {
struct FixtureRequirement {
    std::string id, rule, status, source;
    std::size_t line;
};
struct ScriptCommand {
    std::uint32_t sender;
    OrderCommand message;
    std::vector<std::string> pending;
    std::size_t line;
};
struct ExpectedResponse {
    std::string ref;
    std::uint32_t recipient;
    OrderEvent message;
    std::vector<std::string> pending;
    std::size_t line;
};
struct ExpectedRestingOrder {
    Side side;
    std::int64_t price_ticks;
    std::uint64_t order_id;
    std::uint32_t client_id;
    std::uint64_t client_order_id, leaves_quantity;
    std::size_t line;
};
struct ExpectedBook {
    std::uint32_t symbol_id;
    std::vector<ExpectedRestingOrder> resting;
    std::size_t line;
};
struct ScenarioStep {
    std::size_t number, line;
    ScriptCommand command;
    std::vector<ExpectedResponse> responses;
    std::vector<std::string> gate;
    std::size_t gate_line;
    ExpectedBook book;
};
// Only the parser can construct a Scenario; callers receive read-only access.
class Scenario {
  public:
    const std::string& name() const { return name_; }
    std::uint16_t version() const { return version_; }
    std::uint32_t symbol_id() const { return symbol_id_; }
    std::size_t line() const { return line_; }
    const auto& requirements() const { return requirements_; }
    const auto& steps() const { return steps_; }

  private:
    Scenario() = default;
    friend Scenario parse_scenario(std::istream&);
    std::string name_;
    std::uint16_t version_{};
    std::uint32_t symbol_id_{};
    std::size_t line_{};
    std::vector<FixtureRequirement> requirements_;
    std::vector<ScenarioStep> steps_;
};
Scenario parse_scenario(std::istream& input);

enum class ScriptStatus { not_started, pending_send, awaiting_responses, complete, failed };
class ScriptedClient {
  public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;
    explicit ScriptedClient(Scenario scenario);
    // Pass nondecreasing timestamps from one steady clock; all failures are terminal.
    void start(TimePoint now, Clock::duration step_timeout);
    // Does not read the clock: check_timeout before attempting a send.
    const ScriptCommand* pending_command() const;
    void mark_sent(TimePoint now);
    // recipient identifies the delivery route independently of event.client_id.
    void on_event(std::uint32_t recipient, const OrderEvent& event, TimePoint now);
    void check_timeout(TimePoint now);
    std::string command_progress() const;
    void fail_send(const std::string& reason);
    std::optional<TimePoint> deadline() const {
        if (status_ == ScriptStatus::pending_send || status_ == ScriptStatus::awaiting_responses)
            return deadline_;
        return std::nullopt;
    }
    ScriptStatus status() const { return status_; }
    const std::string& diagnostic() const { return diagnostic_; }
    const Scenario& scenario() const { return scenario_; }

  private:
    void fail(const std::string& reason);
    void begin_step(TimePoint now);
    Scenario scenario_;
    ScriptStatus status_ = ScriptStatus::not_started;
    std::size_t step_ = 0;
    std::vector<unsigned char> received_;
    bool published_ = false;
    Clock::duration timeout_{};
    TimePoint deadline_{};
    std::string diagnostic_;
};
} // namespace hft
