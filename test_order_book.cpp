// Dependency-free tests. CHECK is used instead of assert() so tests
// still run in Release builds where NDEBUG disables assert.

#include <cstdio>
#include <utility>
#include <vector>

#include "lob/order_book.hpp"

using namespace lob;

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            ++g_failures;                                                    \
            std::printf("    FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                    \
    } while (0)

struct Recorder {
    std::vector<Trade>                           trades;
    std::vector<std::pair<OrderId, Qty>>         cancels;
    std::vector<std::pair<OrderId, RejectReason>> rejects;

    void onTrade(const Trade& t) { trades.push_back(t); }
    void onCancel(OrderId id, Qty q) { cancels.emplace_back(id, q); }
    void onReject(OrderId id, RejectReason r) { rejects.emplace_back(id, r); }
};

struct Fixture {
    Recorder rec;
    OrderBook<Recorder> book{1, 1000, 10000, 10000, rec};
};

#define TEST(name) static void name()
#define RUN(name)                          \
    do {                                   \
        int before = g_failures;           \
        name();                            \
        std::printf("%s %s\n",             \
            g_failures == before ? "[PASS]" : "[FAIL]", #name); \
    } while (0)

// ------------------------------------------------------------------- basics

TEST(non_crossing_orders_rest) {
    Fixture f;
    CHECK(f.book.addOrder(1, Side::Buy, OrderType::Limit, 100, 10));
    CHECK(f.book.addOrder(2, Side::Sell, OrderType::Limit, 101, 5));
    CHECK(f.rec.trades.empty());
    CHECK(f.book.bestBid() == 100);
    CHECK(f.book.bestAsk() == 101);
    CHECK(f.book.volumeAt(Side::Buy, 100) == 10);
    CHECK(f.book.volumeAt(Side::Sell, 101) == 5);
    CHECK(f.book.restingOrders() == 2);
}

TEST(exact_cross_fills_both) {
    Fixture f;
    f.book.addOrder(1, Side::Sell, OrderType::Limit, 100, 10);
    f.book.addOrder(2, Side::Buy, OrderType::Limit, 100, 10);
    CHECK(f.rec.trades.size() == 1);
    CHECK(f.rec.trades[0].makerId == 1);
    CHECK(f.rec.trades[0].takerId == 2);
    CHECK(f.rec.trades[0].price == 100);
    CHECK(f.rec.trades[0].qty == 10);
    CHECK(f.rec.trades[0].takerSide == Side::Buy);
    CHECK(!f.book.bestBid().has_value());
    CHECK(!f.book.bestAsk().has_value());
    CHECK(f.book.restingOrders() == 0);
    CHECK(f.book.findOrder(1) == nullptr);
}

TEST(trade_happens_at_maker_price) {
    Fixture f;
    f.book.addOrder(1, Side::Sell, OrderType::Limit, 100, 5);
    f.book.addOrder(2, Side::Buy, OrderType::Limit, 105, 5);  // willing to pay more
    CHECK(f.rec.trades.size() == 1);
    CHECK(f.rec.trades[0].price == 100);
}

TEST(partial_fill_taker_rests_remainder) {
    Fixture f;
    f.book.addOrder(1, Side::Sell, OrderType::Limit, 100, 5);
    f.book.addOrder(2, Side::Buy, OrderType::Limit, 101, 8);
    CHECK(f.rec.trades.size() == 1);
    CHECK(f.rec.trades[0].qty == 5);
    CHECK(f.rec.trades[0].price == 100);
    CHECK(!f.book.bestAsk().has_value());
    CHECK(f.book.bestBid() == 101);
    CHECK(f.book.volumeAt(Side::Buy, 101) == 3);
}

TEST(partial_fill_maker_keeps_remainder) {
    Fixture f;
    f.book.addOrder(1, Side::Sell, OrderType::Limit, 100, 10);
    f.book.addOrder(2, Side::Buy, OrderType::Limit, 100, 4);
    CHECK(f.book.volumeAt(Side::Sell, 100) == 6);
    CHECK(f.book.findOrder(1) != nullptr);
    CHECK(f.book.findOrder(1)->qty == 6);
    CHECK(!f.book.bestBid().has_value());
}

// ----------------------------------------------------------------- priority

TEST(time_priority_within_level) {
    Fixture f;
    f.book.addOrder(1, Side::Sell, OrderType::Limit, 100, 5);
    f.book.addOrder(2, Side::Sell, OrderType::Limit, 100, 5);
    f.book.addOrder(3, Side::Buy, OrderType::Limit, 100, 7);
    CHECK(f.rec.trades.size() == 2);
    CHECK(f.rec.trades[0].makerId == 1);
    CHECK(f.rec.trades[0].qty == 5);
    CHECK(f.rec.trades[1].makerId == 2);
    CHECK(f.rec.trades[1].qty == 2);
    CHECK(f.book.volumeAt(Side::Sell, 100) == 3);
}

TEST(price_priority_best_price_first) {
    Fixture f;
    f.book.addOrder(1, Side::Sell, OrderType::Limit, 102, 5);
    f.book.addOrder(2, Side::Sell, OrderType::Limit, 101, 5);
    f.book.addOrder(3, Side::Buy, OrderType::Limit, 102, 6);
    CHECK(f.rec.trades.size() == 2);
    CHECK(f.rec.trades[0].makerId == 2);
    CHECK(f.rec.trades[0].price == 101);
    CHECK(f.rec.trades[1].makerId == 1);
    CHECK(f.rec.trades[1].price == 102);
    CHECK(f.rec.trades[1].qty == 1);
}

TEST(sweep_stops_at_limit_price) {
    Fixture f;
    f.book.addOrder(1, Side::Sell, OrderType::Limit, 100, 2);
    f.book.addOrder(2, Side::Sell, OrderType::Limit, 101, 2);
    f.book.addOrder(3, Side::Sell, OrderType::Limit, 102, 2);
    f.book.addOrder(4, Side::Buy, OrderType::Limit, 101, 10);
    CHECK(f.rec.trades.size() == 2);
    CHECK(f.book.bestAsk() == 102);
    CHECK(f.book.bestBid() == 101);
    CHECK(f.book.volumeAt(Side::Buy, 101) == 6);
}

TEST(sell_side_sweeps_bids_downward) {
    Fixture f;
    f.book.addOrder(1, Side::Buy, OrderType::Limit, 100, 2);
    f.book.addOrder(2, Side::Buy, OrderType::Limit, 99, 2);
    f.book.addOrder(3, Side::Sell, OrderType::Limit, 99, 3);
    CHECK(f.rec.trades.size() == 2);
    CHECK(f.rec.trades[0].price == 100);
    CHECK(f.rec.trades[1].price == 99);
    CHECK(f.rec.trades[1].qty == 1);
    CHECK(f.book.bestBid() == 99);
    CHECK(f.book.volumeAt(Side::Buy, 99) == 1);
}

// --------------------------------------------------------- market and IOC

TEST(market_order_with_empty_book_is_cancelled) {
    Fixture f;
    CHECK(f.book.addOrder(1, Side::Buy, OrderType::Market, 0, 10));
    CHECK(f.rec.trades.empty());
    CHECK(f.rec.cancels.size() == 1);
    CHECK(f.rec.cancels[0].second == 10);
    CHECK(f.book.restingOrders() == 0);
}

TEST(market_order_sweeps_and_cancels_remainder) {
    Fixture f;
    f.book.addOrder(1, Side::Sell, OrderType::Limit, 100, 3);
    f.book.addOrder(2, Side::Sell, OrderType::Limit, 900, 3);
    f.book.addOrder(3, Side::Buy, OrderType::Market, 0, 10);
    CHECK(f.rec.trades.size() == 2);
    CHECK(f.rec.cancels.size() == 1);
    CHECK(f.rec.cancels[0].second == 4);
    CHECK(!f.book.bestAsk().has_value());
    CHECK(!f.book.bestBid().has_value());
}

TEST(ioc_fills_what_it_can_and_never_rests) {
    Fixture f;
    f.book.addOrder(1, Side::Sell, OrderType::Limit, 100, 3);
    f.book.addOrder(2, Side::Sell, OrderType::Limit, 101, 3);
    f.book.addOrder(3, Side::Buy, OrderType::IOC, 100, 5);
    CHECK(f.rec.trades.size() == 1);
    CHECK(f.rec.trades[0].qty == 3);
    CHECK(f.rec.cancels.size() == 1);
    CHECK(f.rec.cancels[0].second == 2);
    CHECK(!f.book.bestBid().has_value());
    CHECK(f.book.bestAsk() == 101);
}

// ------------------------------------------------------------------ cancel

TEST(cancel_removes_order) {
    Fixture f;
    f.book.addOrder(1, Side::Buy, OrderType::Limit, 100, 10);
    CHECK(f.book.cancelOrder(1));
    CHECK(!f.book.bestBid().has_value());
    CHECK(f.book.restingOrders() == 0);
    CHECK(!f.book.cancelOrder(1));
    CHECK(f.rec.rejects.back().second == RejectReason::UnknownOrder);
}

TEST(cancel_best_level_moves_best_price) {
    Fixture f;
    f.book.addOrder(1, Side::Buy, OrderType::Limit, 100, 1);
    f.book.addOrder(2, Side::Buy, OrderType::Limit, 97, 1);
    f.book.cancelOrder(1);
    CHECK(f.book.bestBid() == 97);
}

TEST(cancel_middle_of_queue_preserves_order) {
    Fixture f;
    f.book.addOrder(1, Side::Sell, OrderType::Limit, 100, 1);
    f.book.addOrder(2, Side::Sell, OrderType::Limit, 100, 1);
    f.book.addOrder(3, Side::Sell, OrderType::Limit, 100, 1);
    f.book.cancelOrder(2);
    f.book.addOrder(4, Side::Buy, OrderType::Limit, 100, 2);
    CHECK(f.rec.trades.size() == 2);
    CHECK(f.rec.trades[0].makerId == 1);
    CHECK(f.rec.trades[1].makerId == 3);
}

TEST(filled_order_cannot_be_cancelled) {
    Fixture f;
    f.book.addOrder(1, Side::Sell, OrderType::Limit, 100, 5);
    f.book.addOrder(2, Side::Buy, OrderType::Limit, 100, 5);
    CHECK(!f.book.cancelOrder(1));
}

// ------------------------------------------------------------------ modify

TEST(modify_reduce_keeps_priority) {
    Fixture f;
    f.book.addOrder(1, Side::Sell, OrderType::Limit, 100, 5);
    f.book.addOrder(2, Side::Sell, OrderType::Limit, 100, 5);
    CHECK(f.book.modifyOrder(1, 100, 2));
    CHECK(f.book.volumeAt(Side::Sell, 100) == 7);
    f.book.addOrder(3, Side::Buy, OrderType::Limit, 100, 3);
    CHECK(f.rec.trades[0].makerId == 1);
    CHECK(f.rec.trades[0].qty == 2);
    CHECK(f.rec.trades[1].makerId == 2);
}

TEST(modify_increase_loses_priority) {
    Fixture f;
    f.book.addOrder(1, Side::Sell, OrderType::Limit, 100, 5);
    f.book.addOrder(2, Side::Sell, OrderType::Limit, 100, 5);
    CHECK(f.book.modifyOrder(1, 100, 6));
    f.book.addOrder(3, Side::Buy, OrderType::Limit, 100, 5);
    CHECK(f.rec.trades.size() == 1);
    CHECK(f.rec.trades[0].makerId == 2);
}

TEST(modify_price_change_can_cross) {
    Fixture f;
    f.book.addOrder(1, Side::Buy, OrderType::Limit, 100, 5);
    f.book.addOrder(2, Side::Sell, OrderType::Limit, 102, 5);
    CHECK(f.book.modifyOrder(2, 100, 5));
    CHECK(f.rec.trades.size() == 1);
    CHECK(f.rec.trades[0].makerId == 1);
    CHECK(f.rec.trades[0].takerId == 2);
    CHECK(f.book.restingOrders() == 0);
}

// ----------------------------------------------------------------- rejects

TEST(invalid_inputs_are_rejected) {
    Fixture f;
    CHECK(!f.book.addOrder(1, Side::Buy, OrderType::Limit, 100, 0));
    CHECK(f.rec.rejects.back().second == RejectReason::InvalidQty);

    CHECK(!f.book.addOrder(1, Side::Buy, OrderType::Limit, 5000, 10));
    CHECK(f.rec.rejects.back().second == RejectReason::InvalidPrice);

    CHECK(!f.book.addOrder(99999, Side::Buy, OrderType::Limit, 100, 10));
    CHECK(f.rec.rejects.back().second == RejectReason::InvalidId);

    CHECK(f.book.addOrder(1, Side::Buy, OrderType::Limit, 100, 10));
    CHECK(!f.book.addOrder(1, Side::Buy, OrderType::Limit, 100, 10));
    CHECK(f.rec.rejects.back().second == RejectReason::DuplicateId);

    CHECK(f.book.restingOrders() == 1);
}

TEST(pool_exhaustion_is_rejected) {
    Recorder rec;
    OrderBook<Recorder> book(1, 1000, 100, 2, rec);  // room for 2 resting orders
    CHECK(book.addOrder(1, Side::Buy, OrderType::Limit, 100, 1));
    CHECK(book.addOrder(2, Side::Buy, OrderType::Limit, 100, 1));
    CHECK(!book.addOrder(3, Side::Buy, OrderType::Limit, 100, 1));
    CHECK(rec.rejects.back().second == RejectReason::PoolExhausted);
}

int main() {
    RUN(non_crossing_orders_rest);
    RUN(exact_cross_fills_both);
    RUN(trade_happens_at_maker_price);
    RUN(partial_fill_taker_rests_remainder);
    RUN(partial_fill_maker_keeps_remainder);
    RUN(time_priority_within_level);
    RUN(price_priority_best_price_first);
    RUN(sweep_stops_at_limit_price);
    RUN(sell_side_sweeps_bids_downward);
    RUN(market_order_with_empty_book_is_cancelled);
    RUN(market_order_sweeps_and_cancels_remainder);
    RUN(ioc_fills_what_it_can_and_never_rests);
    RUN(cancel_removes_order);
    RUN(cancel_best_level_moves_best_price);
    RUN(cancel_middle_of_queue_preserves_order);
    RUN(filled_order_cannot_be_cancelled);
    RUN(modify_reduce_keeps_priority);
    RUN(modify_increase_loses_priority);
    RUN(modify_price_change_can_cross);
    RUN(invalid_inputs_are_rejected);
    RUN(pool_exhaustion_is_rejected);

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
