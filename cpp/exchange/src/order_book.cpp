#include "hft/order_book.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <type_traits>

namespace hft {
namespace {
constexpr auto u32_max = std::numeric_limits<std::uint32_t>::max();
constexpr auto u64_max = std::numeric_limits<std::uint64_t>::max();
// M-14, M-36: market data publishes a level quantity of at most UINT64_MAX-1
// (UINT64_MAX is the wire null), so no resting level may grow past it. Side
// totals are only internal and may reach UINT64_MAX.
constexpr auto level_max = u64_max - 1;

bool fits_level(std::uint64_t level_quantity, std::uint64_t added) {
    return added <= level_max - level_quantity;
}

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::invalid_argument(message);
    }
}

bool valid_side(Side side) { return side == Side::buy || side == Side::sell; }

bool crosses(Side taker_side, std::int64_t level_price, std::int64_t limit) {
    return taker_side == Side::buy ? level_price <= limit : level_price >= limit;
}

struct MatchPlan {
    std::uint64_t remainder;
    std::size_t trades = 0;
};
template <typename Ladder>
MatchPlan plan_matches(const Ladder& opposite, Side side, std::int64_t limit,
                       std::uint64_t quantity) {
    MatchPlan plan{quantity};
    for (const auto& [price, level] : opposite) {
        if (plan.remainder == 0 || !crosses(side, price, limit))
            break;
        for (const auto& maker : level.orders) {
            if (plan.remainder == 0)
                break;
            plan.remainder -= std::min(plan.remainder, maker.leaves_quantity);
            ++plan.trades;
        }
    }
    return plan;
}

void reserve_events(std::vector<OrderEvent>& events, std::size_t trades = 0) {
    const auto available = events.max_size() - events.size();
    if (available == 0 || trades > (available - 1) / 2) {
        throw std::length_error("order book: event capacity exhausted");
    }
    const auto required = events.size() + 1 + 2 * trades;
    if (required > events.capacity()) {
        const auto growth =
            events.capacity() <= events.max_size() / 2 ? events.capacity() * 2 : events.max_size();
        events.reserve(std::max(required, growth));
    }
}
static_assert(std::is_nothrow_copy_constructible_v<OrderEvent>);

template <typename Ladder, typename Order> auto rest(Ladder& ladder, const Order& order) {
    auto [level, inserted] = ladder.try_emplace(order.price_ticks);
    try {
        const auto position = level->second.orders.insert(level->second.orders.end(), order);
        level->second.quantity += order.leaves_quantity;
        return position;
    } catch (...) {
        if (inserted)
            ladder.erase(level);
        throw;
    }
}

template <typename Ladder, typename Iterator>
void erase(Ladder& ladder, std::uint64_t& side_quantity, Iterator position) {
    const auto level = ladder.find(position->price_ticks);
    level->second.quantity -= position->leaves_quantity;
    side_quantity -= position->leaves_quantity;
    level->second.orders.erase(position);
    if (level->second.orders.empty()) {
        ladder.erase(level);
    }
}

template <typename Ladder>
std::uint64_t quantity_at(const Ladder& ladder, std::int64_t price_ticks) {
    const auto level = ladder.find(price_ticks);
    return level == ladder.end() ? 0 : level->second.quantity;
}

template <typename Ladder> void append(const Ladder& ladder, std::vector<RestingOrder>& out) {
    for (const auto& [price, level] : ladder) {
        out.insert(out.end(), level.orders.begin(), level.orders.end());
    }
}
} // namespace

std::size_t OrderBook::KeyHash::operator()(const Key& key) const noexcept {
    auto hash = std::hash<std::uint64_t>{}(key.client_order_id);
    hash ^= std::hash<std::uint32_t>{}(key.client_id) +
            static_cast<std::size_t>(0x9e3779b97f4a7c15ULL) + (hash << 6) + (hash >> 2);
    return hash;
}

OrderBook::OrderBook(std::uint32_t symbol_id) : symbol_id_(symbol_id) {
    require(symbol_id != 0 && symbol_id != u32_max, "order book: invalid symbol");
}

void OrderBook::submit(const NewOrder& order, std::vector<OrderEvent>& events) {
    require(order.symbol_id == symbol_id_, "order book: symbol mismatch");
    require(order.client_id != 0 && order.client_id != u32_max, "order book: invalid client");
    require(order.client_order_id != 0 && order.client_order_id != u64_max,
            "order book: invalid client order id");
    require(valid_side(order.side), "order book: invalid side");
    require(order.price_ticks > 0, "order book: invalid price");
    require(order.quantity != 0 && order.quantity != u64_max, "order book: invalid quantity");

    const Key key{order.client_id, order.client_order_id};
    if (used_ids_.contains(key)) {
        reserve_events(events);
        events.emplace_back(
            reject(key, RequestType::new_order, RejectReason::duplicate_client_order_id));
        return;
    }
    const bool buy = order.side == Side::buy;
    const auto plan = buy ? plan_matches(asks_, order.side, order.price_ticks, order.quantity)
                          : plan_matches(bids_, order.side, order.price_ticks, order.quantity);
    const auto same_side_quantity = buy ? bid_quantity_ : ask_quantity_;
    const auto level_quantity =
        buy ? quantity_at(bids_, order.price_ticks) : quantity_at(asks_, order.price_ticks);
    if (plan.remainder > u64_max - same_side_quantity ||
        !fits_level(level_quantity, plan.remainder)) {
        reserve_events(events);
        used_ids_.insert(key);
        events.emplace_back(reject(key, RequestType::new_order, RejectReason::invalid_quantity));
        return;
    }
    if (next_order_id_ == u64_max || plan.trades > u64_max - next_trade_id_) {
        throw std::overflow_error("order book: exchange identifier space exhausted");
    }
    reserve_events(events, plan.trades);
    RestingOrder taker{order.client_id,   order.client_order_id, next_order_id_, order.side,
                       order.price_ticks, order.quantity,        order.quantity};
    // Allocate every node and output slot before changing matching state. Roll
    // back staged IDs if allocation fails, so the caller can retry the command.
    used_ids_.insert(key);
    try {
        auto [record, inserted] = orders_.emplace(key, Record{false, {}});
        (void)inserted;
        if (plan.remainder != 0) {
            auto resting = taker;
            resting.leaves_quantity = plan.remainder;
            const auto position = buy ? rest(bids_, resting) : rest(asks_, resting);
            record->second = Record{true, position};
        }
    } catch (...) {
        orders_.erase(key);
        used_ids_.erase(key);
        throw;
    }
    ++next_order_id_;
    events.emplace_back(OrderAccepted{taker.client_id, taker.client_order_id, taker.order_id,
                                      symbol_id_, taker.side, taker.price_ticks, taker.quantity});
    if (buy) {
        match(asks_, ask_quantity_, taker, events);
    } else {
        match(bids_, bid_quantity_, taker, events);
    }
    (buy ? bid_quantity_ : ask_quantity_) += plan.remainder;
}

void OrderBook::cancel(const CancelOrder& request, std::vector<OrderEvent>& events) {
    require(request.symbol_id == symbol_id_, "order book: symbol mismatch");
    require(request.client_id != 0 && request.client_id != u32_max, "order book: invalid client");
    require(request.client_order_id != 0 && request.client_order_id != u64_max,
            "order book: invalid client order id");
    require(request.orig_client_order_id != 0 && request.orig_client_order_id != u64_max,
            "order book: invalid original client order id");

    const Key key{request.client_id, request.client_order_id};
    reserve_events(events);
    if (!used_ids_.insert(key).second) {
        events.emplace_back(
            reject(key, RequestType::cancel_order, RejectReason::duplicate_client_order_id));
        return;
    }
    const auto found = orders_.find(Key{request.client_id, request.orig_client_order_id});
    if (found == orders_.end()) {
        events.emplace_back(reject(key, RequestType::cancel_order, RejectReason::unknown_order));
        return;
    }
    auto& record = found->second;
    if (!record.live) {
        events.emplace_back(
            reject(key, RequestType::cancel_order, RejectReason::order_already_done));
        return;
    }
    const auto target = *record.position;
    if (target.side == Side::buy) {
        erase(bids_, bid_quantity_, record.position);
    } else {
        erase(asks_, ask_quantity_, record.position);
    }
    record = Record{false, {}};
    events.emplace_back(OrderCancelled{request.client_id, request.client_order_id,
                                       request.orig_client_order_id, target.order_id, symbol_id_,
                                       target.leaves_quantity});
}

template <typename Ladder>
void OrderBook::match(Ladder& opposite, std::uint64_t& opposite_quantity, RestingOrder& taker,
                      std::vector<OrderEvent>& events) {
    while (taker.leaves_quantity > 0 && !opposite.empty()) {
        const auto level = opposite.begin();
        if (!crosses(taker.side, level->first, taker.price_ticks)) {
            break;
        }
        auto& maker = level->second.orders.front();
        const auto fill = std::min(taker.leaves_quantity, maker.leaves_quantity);
        const auto trade_id = next_trade_id_++;
        maker.leaves_quantity -= fill;
        taker.leaves_quantity -= fill;
        level->second.quantity -= fill;
        opposite_quantity -= fill;
        events.emplace_back(OrderExecuted{maker.client_id, maker.client_order_id, maker.order_id,
                                          symbol_id_, maker.side, trade_id, level->first, fill,
                                          maker.leaves_quantity, Liquidity::maker});
        events.emplace_back(OrderExecuted{taker.client_id, taker.client_order_id, taker.order_id,
                                          symbol_id_, taker.side, trade_id, level->first, fill,
                                          taker.leaves_quantity, Liquidity::taker});
        if (maker.leaves_quantity == 0) {
            orders_.at(Key{maker.client_id, maker.client_order_id}) = Record{false, {}};
            level->second.orders.pop_front();
            if (level->second.orders.empty()) {
                opposite.erase(level);
            }
        }
    }
}

void OrderBook::replace(const ReplaceOrder& request, std::vector<OrderEvent>& events) {
    require(request.symbol_id == symbol_id_, "order book: symbol mismatch");
    require(request.client_id != 0 && request.client_id != u32_max, "order book: invalid client");
    require(request.client_order_id != 0 && request.client_order_id != u64_max,
            "order book: invalid client order id");
    require(request.orig_client_order_id != 0 && request.orig_client_order_id != u64_max,
            "order book: invalid original client order id");
    require(request.price_ticks > 0, "order book: invalid price");
    require(request.quantity != 0 && request.quantity != u64_max, "order book: invalid quantity");

    // M-34: duplicate request ID first; once it passes, the ID is consumed whatever follows.
    const Key key{request.client_id, request.client_order_id};
    if (used_ids_.contains(key)) {
        reserve_events(events);
        events.emplace_back(
            reject(key, RequestType::replace_order, RejectReason::duplicate_client_order_id));
        return;
    }
    // M-28: the key includes the sender, so another client's order is never found.
    const auto found = orders_.find(Key{request.client_id, request.orig_client_order_id});
    if (found == orders_.end() || !found->second.live) {
        reserve_events(events);
        used_ids_.insert(key);
        events.emplace_back(reject(key, RequestType::replace_order,
                                   found == orders_.end() ? RejectReason::unknown_order
                                                          : RejectReason::order_already_done));
        return;
    }
    if (found->second.position->side == Side::buy) {
        replace_live(bids_, bid_quantity_, asks_, ask_quantity_, found->second, key, request,
                     events);
    } else {
        replace_live(asks_, ask_quantity_, bids_, bid_quantity_, found->second, key, request,
                     events);
    }
}

template <typename Own, typename Opposite>
void OrderBook::replace_live(Own& own, std::uint64_t& own_quantity, Opposite& opposite,
                             std::uint64_t& opposite_quantity, Record& record, const Key& key,
                             const ReplaceOrder& request, std::vector<OrderEvent>& events) {
    const RestingOrder current = *record.position;
    // M-29: quantity is the new total; the filled part is total minus open quantity.
    const auto filled = current.quantity - current.leaves_quantity;
    const auto leaves = request.quantity > filled ? request.quantity - filled : 0;
    const auto total = std::max(request.quantity, filled);
    const auto replaced = [&](std::uint64_t open, QueuePriority priority) {
        return OrderReplaced{current.client_id,
                             request.client_order_id,
                             current.client_order_id,
                             current.order_id,
                             symbol_id_,
                             current.side,
                             request.price_ticks,
                             total,
                             open,
                             priority};
    };
    const auto overflow_reject = [&] {
        reserve_events(events);
        used_ids_.insert(key);
        events.emplace_back(
            reject(key, RequestType::replace_order, RejectReason::invalid_quantity));
    };
    const auto level = own.find(current.price_ticks);

    // M-32: reducing to the filled quantity ends the order; nothing trades.
    if (leaves == 0) {
        reserve_events(events);
        used_ids_.insert(key);
        erase(own, own_quantity, record.position);
        record = Record{false, {}};
        events.emplace_back(replaced(0, QueuePriority::lost));
        return;
    }
    if (request.price_ticks == current.price_ticks) {
        if (leaves <= current.leaves_quantity) {
            // M-30: a reduction (or no change) at the same price keeps the queue position.
            reserve_events(events);
            used_ids_.insert(key);
            const auto removed = current.leaves_quantity - leaves;
            level->second.quantity -= removed;
            own_quantity -= removed;
            record.position->leaves_quantity = leaves;
            record.position->quantity = total;
            events.emplace_back(replaced(leaves, QueuePriority::retained));
            return;
        }
        // M-36: check the level and side totals before changing anything.
        const auto added = leaves - current.leaves_quantity;
        if (!fits_level(level->second.quantity, added) || added > u64_max - own_quantity) {
            overflow_reject();
            return;
        }
        reserve_events(events);
        used_ids_.insert(key);
        level->second.quantity += added;
        own_quantity += added;
        record.position->leaves_quantity = leaves;
        record.position->quantity = total;
        // M-30: an increase moves the order to the back of its level. Relinking the
        // existing list node allocates nothing and keeps record.position valid.
        level->second.orders.splice(level->second.orders.end(), level->second.orders,
                                    record.position);
        events.emplace_back(replaced(leaves, QueuePriority::lost));
        return;
    }

    // M-31: a new price may cross; plan the trades like a NewOrder of `leaves` units.
    const auto plan = plan_matches(opposite, current.side, request.price_ticks, leaves);
    // M-36: only the post-match remainder joins level P'; L leaves level P, a different level.
    if (plan.remainder > u64_max - (own_quantity - current.leaves_quantity) ||
        !fits_level(quantity_at(own, request.price_ticks), plan.remainder)) {
        overflow_reject();
        return;
    }
    if (plan.trades > u64_max - next_trade_id_) {
        throw std::overflow_error("order book: exchange identifier space exhausted");
    }
    reserve_events(events, plan.trades);
    // Allocate the ID entry and any new price level before changing matching state, and
    // roll both back if allocation fails, so the caller can retry the command.
    used_ids_.insert(key);
    typename Own::iterator target{};
    try {
        if (plan.remainder != 0) {
            target = own.try_emplace(request.price_ticks).first;
        }
    } catch (...) {
        used_ids_.erase(key);
        throw;
    }
    // Nothing below allocates. Park the order's node outside the book while it trades.
    Queue parked;
    level->second.quantity -= current.leaves_quantity;
    own_quantity -= current.leaves_quantity;
    parked.splice(parked.end(), level->second.orders, record.position);
    if (level->second.orders.empty()) {
        own.erase(level);
    }
    auto& taker = parked.front();
    taker.price_ticks = request.price_ticks;
    taker.quantity = total;
    taker.leaves_quantity = leaves;
    events.emplace_back(replaced(leaves, QueuePriority::lost));
    match(opposite, opposite_quantity, taker, events);
    // match() follows the plan exactly, so the order ends with plan.remainder open,
    // and a target level was created above exactly when that is nonzero.
    if (taker.leaves_quantity == 0) {
        record = Record{false, {}};
        return;
    }
    // M-30, M-9: the remainder rests at the back of its new level.
    target->second.quantity += taker.leaves_quantity;
    own_quantity += taker.leaves_quantity;
    target->second.orders.splice(target->second.orders.end(), parked, parked.begin());
}

OrderRejected OrderBook::reject(const Key& key, RequestType type, RejectReason reason) const {
    return OrderRejected{key.client_id, key.client_order_id, symbol_id_, type, reason};
}

std::optional<std::int64_t> OrderBook::best_bid() const {
    if (bids_.empty()) {
        return std::nullopt;
    }
    return bids_.begin()->first;
}

std::optional<std::int64_t> OrderBook::best_ask() const {
    if (asks_.empty()) {
        return std::nullopt;
    }
    return asks_.begin()->first;
}

std::uint64_t OrderBook::level_quantity(Side side, std::int64_t price_ticks) const {
    require(valid_side(side), "order book: invalid side");
    return side == Side::buy ? quantity_at(bids_, price_ticks) : quantity_at(asks_, price_ticks);
}

std::uint64_t OrderBook::side_quantity(Side side) const {
    require(valid_side(side), "order book: invalid side");
    return side == Side::buy ? bid_quantity_ : ask_quantity_;
}

std::vector<RestingOrder> OrderBook::resting(Side side) const {
    require(valid_side(side), "order book: invalid side");
    std::vector<RestingOrder> out;
    if (side == Side::buy) {
        append(bids_, out);
    } else {
        append(asks_, out);
    }
    return out;
}

std::optional<RestingOrder> OrderBook::live_order(std::uint32_t client_id,
                                                  std::uint64_t client_order_id) const {
    const auto found = orders_.find(Key{client_id, client_order_id});
    if (found == orders_.end() || !found->second.live) {
        return std::nullopt;
    }
    return *found->second.position;
}

std::size_t OrderBook::live_order_count() const {
    std::size_t count = 0;
    for (const auto& [price, level] : bids_) {
        count += level.orders.size();
    }
    for (const auto& [price, level] : asks_) {
        count += level.orders.size();
    }
    return count;
}
} // namespace hft
