#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "lob/object_pool.hpp"
#include "lob/types.hpp"

namespace lob {

// All orders at one price, in arrival (time-priority) order.
struct PriceLevel {
    Order*        head     = nullptr;  // oldest order: matched first
    Order*        tail     = nullptr;  // newest order
    Qty           totalQty = 0;
    std::uint32_t count    = 0;
};

// Single-instrument limit order book with price-time priority matching.
//
// Listener is a template parameter rather than a virtual interface, so
// event callbacks are resolved at compile time and can be inlined.
// It must provide:
//     void onTrade(const Trade&);
//     void onCancel(OrderId id, Qty cancelledQty);
//     void onReject(OrderId id, RejectReason reason);
//
// Design:
//   - Price levels live in two flat arrays indexed by (price - minPrice).
//     Level lookup is O(1) and cache friendly, at the cost of a fixed
//     price range chosen up front.
//   - Each level is an intrusive doubly linked list of Orders (FIFO).
//   - Orders come from a preallocated pool: no heap allocation after
//     construction.
//   - Order ids index directly into a vector of Order*, giving O(1)
//     cancel/modify. This assumes ids are dense integers below maxOrderId,
//     which is how most exchanges assign them.
template <typename Listener>
class OrderBook {
public:
    OrderBook(Price minPrice, Price maxPrice, std::size_t maxOrderId,
              std::size_t maxRestingOrders, Listener& listener)
        : minPrice_(minPrice),
          numLevels_(maxPrice - minPrice + 1),
          bids_(static_cast<std::size_t>(numLevels_)),
          asks_(static_cast<std::size_t>(numLevels_)),
          orderIndex_(maxOrderId, nullptr),
          pool_(maxRestingOrders),
          listener_(listener),
          bestBid_(-1),
          bestAsk_(numLevels_) {}

    OrderBook(const OrderBook&) = delete;
    OrderBook& operator=(const OrderBook&) = delete;

    // ---------------------------------------------------------------- orders

    // Returns false if the order was rejected. A Market order ignores price.
    bool addOrder(OrderId id, Side side, OrderType type, Price price, Qty qty) {
        if (qty <= 0) return reject(id, RejectReason::InvalidQty);
        if (id >= orderIndex_.size()) return reject(id, RejectReason::InvalidId);
        if (orderIndex_[id] != nullptr) return reject(id, RejectReason::DuplicateId);

        std::int64_t limitIdx;
        if (type == OrderType::Market) {
            limitIdx = (side == Side::Buy) ? numLevels_ - 1 : 0;
        } else {
            if (!inRange(price)) return reject(id, RejectReason::InvalidPrice);
            limitIdx = toIndex(price);
        }

        const Qty remaining = (side == Side::Buy) ? matchBuy(id, limitIdx, qty)
                                                  : matchSell(id, limitIdx, qty);
        if (remaining == 0) return true;

        if (type != OrderType::Limit) {
            listener_.onCancel(id, remaining);
            return true;
        }
        return rest(id, side, limitIdx, remaining);
    }

    bool cancelOrder(OrderId id) {
        Order* o = lookup(id);
        if (o == nullptr) return reject(id, RejectReason::UnknownOrder);
        const Qty remaining = o->qty;
        removeResting(o);
        listener_.onCancel(id, remaining);
        return true;
    }

    // Same price and quantity reduced (or unchanged): modified in place,
    // keeps time priority. Anything else (price change or quantity increase):
    // treated as cancel + new order, loses priority, and may trade
    // immediately if the new price crosses. This mirrors real exchange rules.
    bool modifyOrder(OrderId id, Price newPrice, Qty newQty) {
        Order* o = lookup(id);
        if (o == nullptr) return reject(id, RejectReason::UnknownOrder);
        if (newQty <= 0) return reject(id, RejectReason::InvalidQty);
        if (!inRange(newPrice)) return reject(id, RejectReason::InvalidPrice);

        if (newPrice == o->price && newQty <= o->qty) {
            levelOf(o).totalQty -= (o->qty - newQty);
            o->qty = newQty;
            return true;
        }

        const Side side = o->side;
        removeResting(o);
        return addOrder(id, side, OrderType::Limit, newPrice, newQty);
    }

    // --------------------------------------------------------------- queries

    std::optional<Price> bestBid() const {
        if (bestBid_ < 0) return std::nullopt;
        return toPrice(bestBid_);
    }

    std::optional<Price> bestAsk() const {
        if (bestAsk_ >= numLevels_) return std::nullopt;
        return toPrice(bestAsk_);
    }

    Qty volumeAt(Side side, Price price) const {
        if (!inRange(price)) return 0;
        const auto idx = static_cast<std::size_t>(toIndex(price));
        return (side == Side::Buy ? bids_[idx] : asks_[idx]).totalQty;
    }

    const Order* findOrder(OrderId id) const {
        return id < orderIndex_.size() ? orderIndex_[id] : nullptr;
    }

    std::size_t restingOrders() const { return pool_.inUse(); }

    // Visit up to `depth` non-empty levels from the best price outward.
    // f(Price, Qty totalQty, uint32_t orderCount). Not for the hot path.
    template <typename F>
    void forEachLevel(Side side, std::size_t depth, F&& f) const {
        std::size_t seen = 0;
        if (side == Side::Buy) {
            for (std::int64_t i = bestBid_; i >= 0 && seen < depth; --i) {
                const PriceLevel& l = bids_[static_cast<std::size_t>(i)];
                if (l.count) { f(toPrice(i), l.totalQty, l.count); ++seen; }
            }
        } else {
            for (std::int64_t i = bestAsk_; i < numLevels_ && seen < depth; ++i) {
                const PriceLevel& l = asks_[static_cast<std::size_t>(i)];
                if (l.count) { f(toPrice(i), l.totalQty, l.count); ++seen; }
            }
        }
    }

private:
    // -------------------------------------------------------------- matching

    // Incoming buy: consume asks from the lowest price up to limitIdx.
    Qty matchBuy(OrderId takerId, std::int64_t limitIdx, Qty qty) {
        while (qty > 0 && bestAsk_ <= limitIdx) {
            PriceLevel& level = asks_[static_cast<std::size_t>(bestAsk_)];
            qty = matchLevel(level, takerId, Side::Buy, toPrice(bestAsk_), qty);
            if (level.count == 0) advanceBestAsk();
        }
        return qty;
    }

    // Incoming sell: consume bids from the highest price down to limitIdx.
    Qty matchSell(OrderId takerId, std::int64_t limitIdx, Qty qty) {
        while (qty > 0 && bestBid_ >= limitIdx) {
            PriceLevel& level = bids_[static_cast<std::size_t>(bestBid_)];
            qty = matchLevel(level, takerId, Side::Sell, toPrice(bestBid_), qty);
            if (level.count == 0) advanceBestBid();
        }
        return qty;
    }

    // Fill against one level in FIFO order. Returns the taker's remaining qty.
    Qty matchLevel(PriceLevel& level, OrderId takerId, Side takerSide, Price price, Qty qty) {
        while (qty > 0 && level.head != nullptr) {
            Order* maker = level.head;
            const Qty fill = std::min(qty, maker->qty);

            maker->qty     -= fill;
            level.totalQty -= fill;
            qty            -= fill;

            listener_.onTrade(Trade{takerId, maker->id, price, fill, takerSide});

            if (maker->qty == 0) {
                unlink(level, maker);
                orderIndex_[maker->id] = nullptr;
                pool_.release(maker);
            }
        }
        return qty;
    }

    // ------------------------------------------------------------- book ops

    bool rest(OrderId id, Side side, std::int64_t idx, Qty qty) {
        Order* o = pool_.acquire();
        if (o == nullptr) return reject(id, RejectReason::PoolExhausted);

        o->id    = id;
        o->price = toPrice(idx);
        o->qty   = qty;
        o->side  = side;

        if (side == Side::Buy) {
            append(bids_[static_cast<std::size_t>(idx)], o);
            if (idx > bestBid_) bestBid_ = idx;
        } else {
            append(asks_[static_cast<std::size_t>(idx)], o);
            if (idx < bestAsk_) bestAsk_ = idx;
        }
        orderIndex_[id] = o;
        return true;
    }

    void removeResting(Order* o) {
        const std::int64_t idx = toIndex(o->price);
        PriceLevel& level = levelOf(o);
        level.totalQty -= o->qty;
        unlink(level, o);

        if (level.count == 0) {
            if (o->side == Side::Buy && idx == bestBid_) advanceBestBid();
            if (o->side == Side::Sell && idx == bestAsk_) advanceBestAsk();
        }
        orderIndex_[o->id] = nullptr;
        pool_.release(o);
    }

    // Linear scan to the next non-empty level. Cheap when the book is dense
    // near the top, which is the normal case. See README for the bitmap
    // optimization that bounds this for sparse books.
    void advanceBestBid() {
        while (bestBid_ >= 0 && bids_[static_cast<std::size_t>(bestBid_)].count == 0) --bestBid_;
    }

    void advanceBestAsk() {
        while (bestAsk_ < numLevels_ && asks_[static_cast<std::size_t>(bestAsk_)].count == 0) ++bestAsk_;
    }

    static void append(PriceLevel& l, Order* o) {
        o->prev = l.tail;
        o->next = nullptr;
        if (l.tail) l.tail->next = o; else l.head = o;
        l.tail = o;
        ++l.count;
        l.totalQty += o->qty;
    }

    // Caller is responsible for adjusting totalQty.
    static void unlink(PriceLevel& l, Order* o) {
        if (o->prev) o->prev->next = o->next; else l.head = o->next;
        if (o->next) o->next->prev = o->prev; else l.tail = o->prev;
        --l.count;
    }

    // --------------------------------------------------------------- helpers

    PriceLevel& levelOf(const Order* o) {
        const auto idx = static_cast<std::size_t>(toIndex(o->price));
        return o->side == Side::Buy ? bids_[idx] : asks_[idx];
    }

    Order* lookup(OrderId id) const {
        return id < orderIndex_.size() ? orderIndex_[id] : nullptr;
    }

    bool inRange(Price p) const { return p >= minPrice_ && p < minPrice_ + numLevels_; }
    std::int64_t toIndex(Price p) const { return p - minPrice_; }
    Price toPrice(std::int64_t idx) const { return idx + minPrice_; }

    bool reject(OrderId id, RejectReason reason) {
        listener_.onReject(id, reason);
        return false;
    }

    const Price               minPrice_;
    const std::int64_t        numLevels_;
    std::vector<PriceLevel>   bids_;
    std::vector<PriceLevel>   asks_;
    std::vector<Order*>       orderIndex_;
    ObjectPool<Order>         pool_;
    Listener&                 listener_;
    std::int64_t              bestBid_;  // -1 when no bids
    std::int64_t              bestAsk_;  // numLevels_ when no asks
};

}  // namespace lob
