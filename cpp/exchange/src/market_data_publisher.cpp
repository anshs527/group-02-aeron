#include "hft/market_data_publisher.hpp"
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <type_traits>

namespace hft::md {
namespace {
void require(bool condition) {
    if (!condition)
        throw std::runtime_error("market-data feed: inconsistent events or resource exhaustion");
}
} // namespace
Publisher::Publisher(std::uint64_t session, std::uint32_t symbol, PublisherLimits limits)
    : session_(session), symbol_(symbol), limits_(limits) {
    if (!session || session == UINT64_MAX || !symbol || symbol == UINT32_MAX || !limits.orders ||
        !limits.levels || !limits.updates || limits.orders >= UINT32_MAX ||
        limits.levels >= UINT32_MAX || limits.updates >= UINT32_MAX)
        throw std::invalid_argument("invalid market-data publisher configuration");
    orders_.reserve(limits.orders + 1); // One incoming taker can disappear within the batch.
    levels_.reserve(limits.levels);
    next_.reserve(limits.levels);
    snapshot_.reserve(limits.levels);
    updates_.reserve(limits.updates);
}
bool Publisher::before(const Level& a, const Level& b) {
    if (a.side != b.side)
        return a.side == Side::buy;
    return a.side == Side::buy ? a.price > b.price : a.price < b.price;
}
void Publisher::require_healthy() const {
    if (failed_)
        throw std::runtime_error("market-data feed failed; establish a new session");
}
Publisher::Order& Publisher::find(std::uint64_t id, std::uint32_t client,
                                  std::uint64_t client_order) {
    auto it = std::lower_bound(orders_.begin(), orders_.end(), id,
                               [](const Order& o, auto key) { return o.id < key; });
    require(it != orders_.end() && it->id == id && it->client == client &&
            it->client_order == client_order && it->quantity > 0);
    return *it;
}
void Publisher::process(std::span<const OrderEvent> events) {
    require_healthy();
    try {
        require(updates_.empty());
        apply(events);
    } catch (...) {
        fail();
        throw;
    }
}
void Publisher::apply(std::span<const OrderEvent> events) {
    if (events.empty())
        return;
    if (std::holds_alternative<OrderRejected>(events.front())) {
        require(events.size() == 1);
        return;
    }
    const auto* accepted = std::get_if<OrderAccepted>(&events.front());
    const auto* cancelled = std::get_if<OrderCancelled>(&events.front());
    const auto* replaced = std::get_if<OrderReplaced>(&events.front());
    require(accepted || cancelled || replaced);
    // The order whose taker reports may follow: a new order, or a replaced order
    // whose new price crosses (matching-rules.md M-31).
    std::uint64_t taker_id = 0;
    if (accepted) {
        const auto& a = *accepted;
        require(a.symbol_id == symbol_ && a.order_id && a.order_id != UINT64_MAX && a.client_id &&
                a.client_id != UINT32_MAX && a.client_order_id && a.client_order_id != UINT64_MAX &&
                a.price_ticks > 0 && a.quantity && a.quantity != UINT64_MAX &&
                (a.side == Side::buy || a.side == Side::sell));
        require(orders_.size() < limits_.orders + 1);
        const auto it = std::lower_bound(orders_.begin(), orders_.end(), a.order_id,
                                         [](const Order& o, auto id) { return o.id < id; });
        require(it == orders_.end() || it->id != a.order_id);
        require(std::none_of(orders_.begin(), orders_.end(), [&](const Order& o) {
            return o.client == a.client_id && o.client_order == a.client_order_id;
        }));
        orders_.insert(it, {a.order_id, a.client_order_id, a.client_id, a.side, a.price_ticks,
                            a.quantity, a.quantity});
        taker_id = a.order_id;
    } else if (replaced) {
        // The order keeps its IDs, side and cumulative fills; its price, total and
        // open quantity change (protocol.md D-30, matching-rules.md M-29, M-32). A
        // terminal replace (leaves 0) never trades: find() below rejects any fill
        // of an order with nothing open.
        const auto& r = *replaced;
        require(r.symbol_id == symbol_ && r.replace_client_order_id &&
                r.replace_client_order_id != UINT64_MAX && r.price_ticks > 0 && r.quantity &&
                r.quantity != UINT64_MAX && r.leaves_quantity <= r.quantity);
        auto& o = find(r.order_id, r.client_id, r.orig_client_order_id);
        require(o.side == r.side &&
                r.quantity - r.leaves_quantity == o.total - o.quantity); // Fills preserved.
        o.price = r.price_ticks;
        o.quantity = r.leaves_quantity;
        o.total = r.quantity;
        taker_id = r.order_id;
    } else {
        require(events.size() == 1 && cancelled->symbol_id == symbol_);
        auto& o = find(cancelled->order_id, cancelled->client_id, cancelled->orig_client_order_id);
        require(cancelled->cancelled_quantity == o.quantity);
        o.quantity = 0;
    }
    if (taker_id) {
        require((events.size() - 1) % 2 == 0);
        std::uint64_t last_trade = 0;
        for (std::size_t i = 1; i < events.size(); i += 2) {
            const auto* maker = std::get_if<OrderExecuted>(&events[i]);
            const auto* taker = std::get_if<OrderExecuted>(&events[i + 1]);
            require(maker && taker);
            require(maker->liquidity == Liquidity::maker && taker->liquidity == Liquidity::taker &&
                    maker->symbol_id == symbol_ && taker->symbol_id == symbol_ &&
                    maker->trade_id > last_trade && maker->trade_id != UINT64_MAX &&
                    maker->trade_id == taker->trade_id &&
                    maker->fill_quantity == taker->fill_quantity &&
                    maker->fill_price_ticks == taker->fill_price_ticks &&
                    maker->side != taker->side && taker->order_id == taker_id);
            last_trade = maker->trade_id;
            for (const auto* execution : {maker, taker}) {
                auto& o =
                    find(execution->order_id, execution->client_id, execution->client_order_id);
                require(o.side == execution->side && execution->fill_quantity > 0 &&
                        execution->fill_quantity <= o.quantity &&
                        execution->leaves_quantity == o.quantity - execution->fill_quantity &&
                        execution->fill_price_ticks > 0);
                if (execution == maker)
                    require(o.price == execution->fill_price_ticks);
                else
                    require(o.side == Side::buy ? o.price >= execution->fill_price_ticks
                                                : o.price <= execution->fill_price_ticks);
                o.quantity = execution->leaves_quantity;
            }
        }
    }
    std::erase_if(orders_, [](const Order& o) { return o.quantity == 0; });
    require(orders_.size() <= limits_.orders);
    next_.clear();
    for (const auto& o : orders_) {
        Level key{o.side, o.price, o.quantity};
        auto it = std::lower_bound(next_.begin(), next_.end(), key, before);
        if (it != next_.end() && it->side == key.side && it->price == key.price) {
            require(o.quantity < UINT64_MAX - it->quantity);
            it->quantity += o.quantity;
        } else {
            require(next_.size() < limits_.levels);
            next_.insert(it, key);
        }
    }
    auto bid = std::find_if(next_.begin(), next_.end(),
                            [](const Level& l) { return l.side == Side::buy; });
    auto ask = std::find_if(next_.begin(), next_.end(),
                            [](const Level& l) { return l.side == Side::sell; });
    require(bid == next_.end() || ask == next_.end() || bid->price < ask->price);
    std::size_t old = 0, current = 0;
    while (old < levels_.size() || current < next_.size()) {
        Level value{};
        bool changed = true;
        if (current == next_.size() ||
            (old < levels_.size() && before(levels_[old], next_[current]))) {
            value = levels_[old++];
            value.quantity = 0;
        } else if (old == levels_.size() || before(next_[current], levels_[old])) {
            value = next_[current++];
        } else {
            value = next_[current++];
            changed = value.quantity != levels_[old++].quantity;
        }
        if (changed) {
            require(updates_.size() < limits_.updates && sequence_ < UINT64_MAX - 1);
            updates_.push_back({session_, symbol_, sequence_ + 1,
                                static_cast<std::uint32_t>(updates_.size()), 0, value.side,
                                value.price, value.quantity});
        }
    }
    if (!updates_.empty()) {
        ++sequence_;
        for (auto& u : updates_)
            u.update_count = static_cast<std::uint32_t>(updates_.size());
    }
    levels_.swap(next_);
}
void Publisher::capture_snapshot() {
    require_healthy();
    try {
        require(!snapshot_active_ && updates_.empty() && snapshot_id_ < UINT64_MAX - 1);
        snapshot_.assign(levels_.begin(), levels_.end());
        snapshot_sequence_ = sequence_;
        ++snapshot_id_;
        snapshot_cursor_ = 0;
        snapshot_active_ = true;
    } catch (...) {
        fail();
        throw;
    }
}
} // namespace hft::md
