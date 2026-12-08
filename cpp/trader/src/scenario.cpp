#include "hft/scripted_client.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace hft {
namespace {
[[noreturn]] void invalid(std::size_t line, const std::string& reason) {
    throw std::invalid_argument("fixture line " + std::to_string(line) + ": " + reason);
}
struct Fields {
    std::size_t line;
    std::map<std::string, std::string> values;
    std::string take(const std::string& key) {
        auto it = values.find(key);
        if (it == values.end())
            invalid(line, "missing " + key);
        auto value = it->second;
        values.erase(it);
        return value;
    }
    std::string optional(const std::string& key) {
        return values.contains(key) ? take(key) : std::string{};
    }
    template <typename T>
    T number(const std::string& key, bool zero = false,
             T maximum = std::numeric_limits<T>::max() - 1) {
        auto value = take(key);
        T result{};
        auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), result);
        if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos ||
            (value.size() > 1 && value.front() == '0') || error != std::errc{} ||
            end != value.data() + value.size() || (!zero && result == 0) || result > maximum)
            invalid(line, "invalid integer " + key + "=" + value);
        return result;
    }
    std::uint32_t id32(const std::string& key) { return number<std::uint32_t>(key); }
    std::uint64_t id64(const std::string& key, bool zero = false) {
        return number<std::uint64_t>(key, zero);
    }
    std::int64_t price(const std::string& key) {
        return number<std::int64_t>(key, false, std::numeric_limits<std::int64_t>::max());
    }
    Side side() {
        auto value = take("side");
        if (value == "Buy")
            return Side::buy;
        if (value == "Sell")
            return Side::sell;
        invalid(line, "invalid side " + value);
    }
    // Enum values use the schema's validValue names (schemas/trading.xml).
    template <typename T>
    T choice(const std::string& key, const std::vector<std::pair<const char*, T>>& names) {
        auto value = take(key);
        for (const auto& [name, result] : names)
            if (value == name)
                return result;
        invalid(line, "invalid " + key + " " + value);
    }
    Liquidity liquidity() {
        return choice<Liquidity>("liquidity",
                                 {{"Maker", Liquidity::maker}, {"Taker", Liquidity::taker}});
    }
    QueuePriority priority() {
        return choice<QueuePriority>(
            "priority", {{"Retained", QueuePriority::retained}, {"Lost", QueuePriority::lost}});
    }
    RequestType request_type() {
        return choice<RequestType>("requestType", {{"NewOrder", RequestType::new_order},
                                                   {"CancelOrder", RequestType::cancel_order},
                                                   {"ReplaceOrder", RequestType::replace_order}});
    }
    RejectReason reason() {
        using R = RejectReason;
        return choice<R>("rejectReason", {{"MalformedMessage", R::malformed_message},
                                          {"UnsupportedVersion", R::unsupported_version},
                                          {"UnknownClient", R::unknown_client},
                                          {"UnknownSymbol", R::unknown_symbol},
                                          {"InvalidSide", R::invalid_side},
                                          {"InvalidPrice", R::invalid_price},
                                          {"InvalidQuantity", R::invalid_quantity},
                                          {"DuplicateClientOrderId", R::duplicate_client_order_id},
                                          {"UnknownOrder", R::unknown_order},
                                          {"OrderAlreadyDone", R::order_already_done},
                                          {"Throttled", R::throttled},
                                          {"InternalError", R::internal_error}});
    }
    void finish() const {
        if (!values.empty())
            invalid(line, "unknown field " + values.begin()->first);
    }
};
std::vector<std::string> list(const std::string& text, std::size_t line) {
    std::vector<std::string> result;
    std::size_t begin = 0;
    do {
        auto end = text.find(',', begin);
        auto item = text.substr(begin, end == std::string::npos ? end : end - begin);
        if (item.empty() || std::find(result.begin(), result.end(), item) != result.end())
            invalid(line, "empty or duplicate list entry");
        result.push_back(item);
        if (end == std::string::npos)
            break;
        begin = end + 1;
    } while (true);
    return result;
}
std::vector<std::string> pending(Fields& fields, const std::set<std::string>& requirements) {
    auto text = fields.optional("pending");
    if (text.empty())
        return {};
    auto result = list(text, fields.line);
    for (const auto& id : result)
        if (!requirements.contains(id))
            invalid(fields.line, "unknown pending requirement " + id);
    return result;
}
// Replace messages exist from schema version 2 (protocol.md section 14).
void require_replace_version(std::uint16_t version, std::size_t line, const std::string& type) {
    if (version < replace_min_version)
        invalid(line, type + " requires fixture version 2");
}
OrderCommand command(Fields& f, std::uint16_t version) {
    auto type = f.take("msg");
    if (type == "NewOrder")
        return NewOrder{f.id32("clientId"), f.id64("clientOrderId"), f.id32("symbolId"),
                        f.side(),           f.price("priceTicks"),   f.id64("quantity")};
    if (type == "CancelOrder")
        return CancelOrder{f.id32("clientId"), f.id64("clientOrderId"), f.id64("origClientOrderId"),
                           f.id32("symbolId")};
    if (type == "ReplaceOrder") {
        require_replace_version(version, f.line, type);
        return ReplaceOrder{f.id32("clientId"),          f.id64("clientOrderId"),
                            f.id64("origClientOrderId"), f.id32("symbolId"),
                            f.price("priceTicks"),       f.id64("quantity")};
    }
    invalid(f.line, "unsupported command " + type);
}
OrderEvent event(Fields& f, std::uint16_t version) {
    auto type = f.take("msg");
    if (type == "OrderAccepted")
        return OrderAccepted{
            f.id32("clientId"), f.id64("clientOrderId"), f.id64("orderId"), f.id32("symbolId"),
            f.side(),           f.price("priceTicks"),   f.id64("quantity")};
    if (type == "OrderExecuted")
        return OrderExecuted{f.id32("clientId"),
                             f.id64("clientOrderId"),
                             f.id64("orderId"),
                             f.id32("symbolId"),
                             f.side(),
                             f.id64("tradeId"),
                             f.price("fillPriceTicks"),
                             f.id64("fillQuantity"),
                             f.id64("leavesQuantity", true),
                             f.liquidity()};
    if (type == "OrderCancelled")
        return OrderCancelled{f.id32("clientId"),          f.id64("cancelClientOrderId"),
                              f.id64("origClientOrderId"), f.id64("orderId"),
                              f.id32("symbolId"),          f.id64("cancelledQuantity")};
    if (type == "OrderReplaced") {
        require_replace_version(version, f.line, type);
        return OrderReplaced{f.id32("clientId"),
                             f.id64("replaceClientOrderId"),
                             f.id64("origClientOrderId"),
                             f.id64("orderId"),
                             f.id32("symbolId"),
                             f.side(),
                             f.price("priceTicks"),
                             f.id64("quantity"),
                             f.id64("leavesQuantity", true),
                             f.priority()};
    }
    if (type == "OrderRejected") {
        // A fixture names the symbol: rejects with a null symbol are gateway-only
        // (protocol.md section 5.1) and belong in gateway tests.
        OrderRejected rejected{f.id32("clientId"), f.id64("clientOrderId"), f.id32("symbolId"),
                               f.request_type(), f.reason()};
        if (rejected.request_type == RequestType::replace_order)
            require_replace_version(version, f.line, "ReplaceOrder reject");
        return rejected;
    }
    invalid(f.line, "unsupported response " + type);
}
template <typename Message>
void identity(const Message& message, std::uint32_t client, std::uint32_t symbol,
              std::size_t line) {
    std::visit(
        [&](const auto& m) {
            if (m.client_id != client)
                invalid(line, "sender/recipient differs from clientId");
            if (m.symbol_id != symbol)
                invalid(line, "symbolId differs from scenario");
        },
        message);
}
} // namespace

Scenario parse_scenario(std::istream& input) {
    Scenario result;
    enum class Phase { scenario, preamble, command, responses, book, resting };
    auto phase = Phase::scenario;
    std::set<std::string> requirements, refs;
    std::size_t remaining = 0, line_number = 0;
    std::string line;
    while (std::getline(input, line)) {
        ++line_number;
        if (std::any_of(line.begin(), line.end(),
                        [](unsigned char c) { return c > 126 || (c < 32 && c != '\t'); }))
            invalid(line_number, "expected ASCII text with LF line endings");
        std::istringstream tokens(line);
        std::string directive;
        if (!(tokens >> directive) || directive.front() == '#')
            continue;
        Fields f{line_number, {}};
        std::string token;
        while (tokens >> token) {
            auto equal = token.find('=');
            if (equal == std::string::npos || equal == 0 || equal + 1 == token.size() ||
                token.find('=', equal + 1) != std::string::npos)
                invalid(line_number, "expected key=value token");
            if (!f.values.emplace(token.substr(0, equal), token.substr(equal + 1)).second)
                invalid(line_number, "duplicate key " + token.substr(0, equal));
        }
        if (directive == "scenario:" && phase == Phase::scenario) {
            result.name_ = f.take("name");
            if (f.id32("schemaId") != schema_id)
                invalid(line_number, "unsupported schemaId");
            result.version_ = f.number<std::uint16_t>("version");
            if (result.version_ != 1 && result.version_ != 2)
                invalid(line_number, "unsupported version");
            result.symbol_id_ = f.id32("symbolId");
            result.line_ = line_number;
            phase = Phase::preamble;
        } else if (directive == "requires:" && phase == Phase::preamble) {
            FixtureRequirement r{f.take("id"), f.take("rule"), f.take("status"),
                                 f.optional("source"), line_number};
            if (r.status != "pending-review")
                invalid(line_number, "unsupported requirement status");
            if (r.id.find(',') != std::string::npos || !requirements.insert(r.id).second)
                invalid(line_number, "invalid or duplicate requirement " + r.id);
            result.requirements_.push_back(std::move(r));
        } else if (directive == "step:" &&
                   (phase == Phase::preamble || (phase == Phase::resting && remaining == 0))) {
            auto n = f.number<std::size_t>("n");
            if (n != result.steps_.size() + 1)
                invalid(line_number, "steps must be contiguous from 1");
            ScenarioStep step{};
            step.number = n;
            step.line = line_number;
            result.steps_.push_back(std::move(step));
            phase = Phase::command;
        } else if (directive == "cmd:" && phase == Phase::command) {
            auto& c = result.steps_.back().command;
            c.sender = f.id32("from");
            c.message = command(f, result.version_);
            identity(c.message, c.sender, result.symbol_id_, line_number);
            c.pending = pending(f, requirements);
            c.line = line_number;
            phase = Phase::responses;
        } else if (directive == "expect:" && phase == Phase::responses) {
            ExpectedResponse e{};
            e.ref = f.take("ref");
            if (e.ref.find(',') != std::string::npos || !refs.insert(e.ref).second)
                invalid(line_number, "invalid or duplicate response ref " + e.ref);
            e.recipient = f.id32("to");
            e.message = event(f, result.version_);
            identity(e.message, e.recipient, result.symbol_id_, line_number);
            e.pending = pending(f, requirements);
            e.line = line_number;
            result.steps_.back().responses.push_back(std::move(e));
        } else if (directive == "gate:" && phase == Phase::responses) {
            auto& step = result.steps_.back();
            step.gate = list(f.take("wait"), line_number);
            step.gate_line = line_number;
            if (step.responses.empty() || step.gate.size() != step.responses.size())
                invalid(line_number, "gate must list every response exactly once");
            for (const auto& e : step.responses)
                if (std::find(step.gate.begin(), step.gate.end(), e.ref) == step.gate.end())
                    invalid(line_number, "gate missing response " + e.ref);
            phase = Phase::book;
        } else if (directive == "book:" && phase == Phase::book) {
            auto& book = result.steps_.back().book;
            book.symbol_id = f.id32("symbolId");
            if (book.symbol_id != result.symbol_id_)
                invalid(line_number, "book symbolId differs from scenario");
            book.line = line_number;
            remaining = f.number<std::size_t>("resting", true);
            phase = Phase::resting;
        } else if (directive == "resting:" && phase == Phase::resting && remaining > 0) {
            result.steps_.back().book.resting.push_back(
                {f.side(), f.price("priceTicks"), f.id64("orderId"), f.id32("clientId"),
                 f.id64("clientOrderId"), f.id64("leavesQuantity"), line_number});
            --remaining;
        } else {
            invalid(line_number, "unexpected directive " + directive);
        }
        f.finish();
    }
    if (input.bad() || (input.fail() && !input.eof()))
        invalid(line_number + 1, "input read failure");
    if (phase != Phase::resting || remaining != 0 || result.steps_.empty())
        invalid(line_number + 1, "incomplete scenario");
    return result;
}
} // namespace hft
