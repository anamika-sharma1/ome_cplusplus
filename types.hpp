#pragma once

#include <cstdint>

namespace lob {

// Prices are integer ticks, never floating point: exact comparison,
// no rounding errors, and they double as array indices.
using OrderId = std::uint64_t;
using Price   = std::int64_t;
using Qty     = std::int64_t;

enum class Side : std::uint8_t { Buy, Sell };

enum class OrderType : std::uint8_t {
    Limit,   // match what crosses, rest the remainder
    Market,  // match at any price, cancel the remainder
    IOC      // immediate-or-cancel: match up to limit price, cancel the remainder
};

enum class RejectReason : std::uint8_t {
    InvalidQty,
    InvalidPrice,
    InvalidId,
    DuplicateId,
    UnknownOrder,
    PoolExhausted
};

// A resting order. prev/next make it an intrusive doubly linked list node,
// so a price level needs no separate container and removal is O(1).
struct Order {
    OrderId id;
    Price   price;
    Qty     qty;
    Order*  prev;
    Order*  next;
    Side    side;
};

struct Trade {
    OrderId takerId;
    OrderId makerId;
    Price   price;  // always the maker's (resting) price
    Qty     qty;
    Side    takerSide;
};

inline const char* toString(RejectReason r) {
    switch (r) {
        case RejectReason::InvalidQty:    return "InvalidQty";
        case RejectReason::InvalidPrice:  return "InvalidPrice";
        case RejectReason::InvalidId:     return "InvalidId";
        case RejectReason::DuplicateId:   return "DuplicateId";
        case RejectReason::UnknownOrder:  return "UnknownOrder";
        case RejectReason::PoolExhausted: return "PoolExhausted";
    }
    return "?";
}

}  // namespace lob
