// matchbox — core value types for the matching engine.
#pragma once

#include <cstdint>

namespace mb {

using OrderId = std::uint64_t;
using Price   = std::int64_t;   // integer ticks (avoids floating-point money)
using Qty     = std::uint64_t;
using Seq     = std::uint64_t;  // monotonic trade sequence number

enum class Side : std::uint8_t { Buy, Sell };

enum class OrdType : std::uint8_t {
    Limit,   // rest the unfilled remainder on the book
    Market,  // cross at any price; drop the unfilled remainder
    Ioc,     // immediate-or-cancel: cross up to the limit; drop the remainder
    Fok,     // fill-or-kill: fill the whole quantity at once, or reject entirely
};

enum class RejectReason : std::uint8_t {
    ZeroQuantity,
    DuplicateId,
    FillOrKillUnfillable,
};

// One execution between an aggressing (taker) order and a resting (maker) order.
// The trade always prints at the maker's resting price (price-time priority).
struct Trade {
    Seq     seq;        // global execution sequence (0-based, monotonically increasing)
    OrderId taker;      // the incoming aggressor
    OrderId maker;      // the resting order it matched against
    Side    taker_side; // side of the aggressor
    Price   price;      // execution price = maker's resting price
    Qty     qty;        // executed quantity

    friend bool operator==(const Trade&, const Trade&) = default;
};

constexpr const char* to_string(Side s) noexcept {
    return s == Side::Buy ? "BUY" : "SELL";
}

constexpr const char* to_string(OrdType t) noexcept {
    switch (t) {
        case OrdType::Limit:  return "LIMIT";
        case OrdType::Market: return "MARKET";
        case OrdType::Ioc:    return "IOC";
        case OrdType::Fok:    return "FOK";
    }
    return "?";
}

} // namespace mb
