// matchbox — a single-instrument limit-order-book matching engine.
//
// Price-time priority: incoming orders match resting orders best-price-first,
// then first-in-first-out within a price level. Executions print at the resting
// (passive) order's price. The book is never left crossed.
//
// Design notes
// ------------
//   * Each side is a std::map keyed by price (bids descending, asks ascending),
//     so the best price is always begin(). Within a level, resting orders live
//     in a std::list (stable FIFO; O(1) splice-free erase from the middle).
//   * An OrderId -> {side, price, list iterator} index gives O(1) cancel.
//   * Events are reported through an EventSink so callers can record, stream,
//     or ignore them at zero cost (NullSink). No allocations on the hot path
//     beyond the book's own nodes.
//
// Complexity: submit/cancel are O(log L + f) where L = distinct price levels and
// f = resting orders consumed by the fill.
#pragma once

#include "matchbox/types.hpp"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace mb {

// Sink for engine events. Override what you care about; the rest are no-ops.
struct EventSink {
    virtual ~EventSink() = default;
    virtual void on_accept(OrderId /*id*/, Side, Price, Qty /*resting qty*/) {}
    virtual void on_trade(const Trade&) {}
    virtual void on_cancel(OrderId /*id*/, Qty /*qty removed from book*/) {}   // user-cancelled a resting order
    virtual void on_unfilled(OrderId /*id*/, Qty /*qty dropped*/) {}           // Market/IOC remainder that never rested
    virtual void on_reject(OrderId /*id*/, RejectReason) {}
};

struct NullSink : EventSink {};

struct DepthLevel {
    Price       price;
    Qty         qty;     // aggregate resting quantity at this price
    std::size_t orders;  // number of resting orders at this price
};

class OrderBook {
public:
    // Submit a new order. Emits events through `sink`. Returns false (and emits
    // on_reject) on a validation failure; true if the order was processed.
    bool submit(OrderId id, Side side, OrdType type, Price price, Qty qty, EventSink& sink);
    bool submit(OrderId id, Side side, OrdType type, Price price, Qty qty) {
        NullSink n;
        return submit(id, side, type, price, qty, n);
    }

    // Cancel a resting order by id. Returns true iff it was resting and removed.
    bool cancel(OrderId id, EventSink& sink);
    bool cancel(OrderId id) {
        NullSink n;
        return cancel(id, n);
    }

    std::optional<Price> best_bid() const {
        if (bids_.empty()) return std::nullopt;
        return bids_.begin()->first;
    }
    std::optional<Price> best_ask() const {
        if (asks_.empty()) return std::nullopt;
        return asks_.begin()->first;
    }
    Qty         qty_at(Side side, Price price) const;
    bool        contains(OrderId id) const { return index_.find(id) != index_.end(); }
    std::size_t resting_count() const { return index_.size(); }

    // Top `levels` price points on `side`, best first.
    std::vector<DepthLevel> depth(Side side, std::size_t levels) const;

    // Throws std::logic_error if any internal invariant is violated (test aid).
    void check_invariants() const;

private:
    struct Resting {
        OrderId id;
        Qty     qty;
        Price   price;
    };
    using OrderList = std::list<Resting>;
    struct Level {
        Qty       total = 0;  // sum of orders' qty (cached for O(1) depth/availability)
        OrderList orders;     // FIFO: front = oldest = highest time priority
    };
    using Bids = std::map<Price, Level, std::greater<Price>>;  // highest price first
    using Asks = std::map<Price, Level, std::less<Price>>;     // lowest price first
    struct Locator {
        Side                side;
        Price               price;
        OrderList::iterator it;
    };

    Bids                                 bids_;
    Asks                                 asks_;
    std::unordered_map<OrderId, Locator> index_;
    Seq                                  trade_seq_ = 0;

    // Walk the opposite book best-first, filling `remaining` against levels for
    // which crosses(level_price) is true. Updates `remaining` in place.
    template <class BookMap, class Crosses>
    void match(BookMap& opp, OrderId taker, Side taker_side, Qty& remaining, Crosses crosses, EventSink& sink);

    // Total resting quantity reachable by an aggressor (used by fill-or-kill).
    template <class BookMap, class Crosses>
    Qty available(const BookMap& opp, Crosses crosses) const;

    void rest_buy(OrderId id, Price price, Qty qty);
    void rest_sell(OrderId id, Price price, Qty qty);
};

inline bool OrderBook::submit(OrderId id, Side side, OrdType type, Price price, Qty qty, EventSink& sink) {
    if (qty == 0) {
        sink.on_reject(id, RejectReason::ZeroQuantity);
        return false;
    }
    if (index_.find(id) != index_.end()) {  // id of an order currently resting
        sink.on_reject(id, RejectReason::DuplicateId);
        return false;
    }

    const bool is_market = (type == OrdType::Market);
    Qty        remaining = qty;

    if (side == Side::Buy) {
        auto crosses = [&](Price p) { return is_market || p <= price; };
        if (type == OrdType::Fok && available(asks_, crosses) < qty) {
            sink.on_reject(id, RejectReason::FillOrKillUnfillable);
            return false;
        }
        match(asks_, id, side, remaining, crosses, sink);
    } else {
        auto crosses = [&](Price p) { return is_market || p >= price; };
        if (type == OrdType::Fok && available(bids_, crosses) < qty) {
            sink.on_reject(id, RejectReason::FillOrKillUnfillable);
            return false;
        }
        match(bids_, id, side, remaining, crosses, sink);
    }

    if (remaining > 0) {
        if (type == OrdType::Limit) {
            if (side == Side::Buy) rest_buy(id, price, remaining);
            else                   rest_sell(id, price, remaining);
            sink.on_accept(id, side, price, remaining);
        } else {
            sink.on_unfilled(id, remaining);  // Market / IOC remainder (FOK fills fully or was rejected)
        }
    }
    return true;
}

template <class BookMap, class Crosses>
inline void OrderBook::match(BookMap& opp, OrderId taker, Side taker_side, Qty& remaining, Crosses crosses, EventSink& sink) {
    auto lvl = opp.begin();
    while (remaining > 0 && lvl != opp.end() && crosses(lvl->first)) {
        Level& L = lvl->second;
        while (remaining > 0 && !L.orders.empty()) {
            Resting&  r = L.orders.front();
            const Qty t = std::min(remaining, r.qty);
            sink.on_trade(Trade{trade_seq_++, taker, r.id, taker_side, r.price, t});
            remaining -= t;
            r.qty     -= t;
            L.total   -= t;
            if (r.qty == 0) {
                index_.erase(r.id);
                L.orders.pop_front();
            }
        }
        if (L.orders.empty()) lvl = opp.erase(lvl);
        else                  ++lvl;
    }
}

template <class BookMap, class Crosses>
inline Qty OrderBook::available(const BookMap& opp, Crosses crosses) const {
    Qty sum = 0;
    for (auto it = opp.begin(); it != opp.end() && crosses(it->first); ++it) sum += it->second.total;
    return sum;
}

inline void OrderBook::rest_buy(OrderId id, Price price, Qty qty) {
    Level& L = bids_[price];
    L.total += qty;
    L.orders.push_back(Resting{id, qty, price});
    index_[id] = Locator{Side::Buy, price, std::prev(L.orders.end())};
}

inline void OrderBook::rest_sell(OrderId id, Price price, Qty qty) {
    Level& L = asks_[price];
    L.total += qty;
    L.orders.push_back(Resting{id, qty, price});
    index_[id] = Locator{Side::Sell, price, std::prev(L.orders.end())};
}

inline bool OrderBook::cancel(OrderId id, EventSink& sink) {
    auto it = index_.find(id);
    if (it == index_.end()) return false;
    const Locator loc = it->second;
    const Qty     q   = loc.it->qty;
    if (loc.side == Side::Buy) {
        auto lit = bids_.find(loc.price);
        lit->second.total -= q;
        lit->second.orders.erase(loc.it);
        if (lit->second.orders.empty()) bids_.erase(lit);
    } else {
        auto lit = asks_.find(loc.price);
        lit->second.total -= q;
        lit->second.orders.erase(loc.it);
        if (lit->second.orders.empty()) asks_.erase(lit);
    }
    index_.erase(it);
    sink.on_cancel(id, q);
    return true;
}

inline Qty OrderBook::qty_at(Side side, Price price) const {
    if (side == Side::Buy) {
        auto it = bids_.find(price);
        return it == bids_.end() ? 0 : it->second.total;
    }
    auto it = asks_.find(price);
    return it == asks_.end() ? 0 : it->second.total;
}

inline std::vector<DepthLevel> OrderBook::depth(Side side, std::size_t levels) const {
    std::vector<DepthLevel> out;
    auto collect = [&](const auto& book) {
        for (const auto& [p, L] : book) {
            if (out.size() >= levels) break;
            out.push_back(DepthLevel{p, L.total, L.orders.size()});
        }
    };
    if (side == Side::Buy) collect(bids_);
    else                   collect(asks_);
    return out;
}

inline void OrderBook::check_invariants() const {
    if (!bids_.empty() && !asks_.empty()) {
        if (!(bids_.begin()->first < asks_.begin()->first))
            throw std::logic_error("book is crossed: best_bid >= best_ask");
    }
    std::size_t counted = 0;
    auto        check_side = [&](const auto& book, Side side) {
        for (const auto& [p, L] : book) {
            if (L.orders.empty()) throw std::logic_error("empty price level present");
            Qty sum = 0;
            for (const auto& r : L.orders) {
                if (r.qty == 0) throw std::logic_error("zero-quantity resting order");
                if (r.price != p) throw std::logic_error("resting order price != level price");
                auto ix = index_.find(r.id);
                if (ix == index_.end()) throw std::logic_error("resting order missing from index");
                if (ix->second.side != side || ix->second.price != p)
                    throw std::logic_error("index locator mismatch");
                sum += r.qty;
                ++counted;
            }
            if (sum != L.total) throw std::logic_error("cached level total mismatch");
        }
    };
    check_side(bids_, Side::Buy);
    check_side(asks_, Side::Sell);
    if (counted != index_.size()) throw std::logic_error("index size mismatch");
}

} // namespace mb
