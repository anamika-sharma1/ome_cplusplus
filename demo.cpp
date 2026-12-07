// Small walkthrough: places a few orders and prints every event and the book.

#include <cstdio>

#include "lob/order_book.hpp"

using namespace lob;

struct Printer {
    void onTrade(const Trade& t) {
        std::printf("  TRADE   taker=%llu maker=%llu  %lld @ %lld  (aggressor: %s)\n",
                    (unsigned long long)t.takerId, (unsigned long long)t.makerId,
                    (long long)t.qty, (long long)t.price,
                    t.takerSide == Side::Buy ? "buy" : "sell");
    }
    void onCancel(OrderId id, Qty q) {
        std::printf("  CANCEL  id=%llu  qty=%lld\n", (unsigned long long)id, (long long)q);
    }
    void onReject(OrderId id, RejectReason r) {
        std::printf("  REJECT  id=%llu  reason=%s\n", (unsigned long long)id, toString(r));
    }
};

template <typename Book>
void printBook(const Book& book) {
    // Collect asks so they print highest first, like a price ladder.
    Price px[5]; Qty qs[5]; std::uint32_t cs[5]; int n = 0;
    book.forEachLevel(Side::Sell, 5, [&](Price p, Qty q, std::uint32_t c) {
        px[n] = p; qs[n] = q; cs[n] = c; ++n;
    });
    std::printf("      price    qty\n");
    for (int i = n - 1; i >= 0; --i)
        std::printf("  ask %6lld  %5lld  (%u orders)\n", (long long)px[i], (long long)qs[i], cs[i]);
    std::printf("  -----------------\n");
    book.forEachLevel(Side::Buy, 5, [](Price p, Qty q, std::uint32_t c) {
        std::printf("  bid %6lld  %5lld  (%u orders)\n", (long long)p, (long long)q, c);
    });
    std::printf("\n");
}

int main() {
    Printer printer;
    // Prices are in ticks; e.g. with a 0.05 tick, 2000 means 100.00.
    OrderBook<Printer> book(1, 10000, 1000, 1000, printer);

    std::printf("Build the book:\n");
    book.addOrder(1, Side::Buy,  OrderType::Limit, 1000, 50);
    book.addOrder(2, Side::Buy,  OrderType::Limit,  999, 30);
    book.addOrder(3, Side::Sell, OrderType::Limit, 1001, 40);
    book.addOrder(4, Side::Sell, OrderType::Limit, 1001, 20);
    book.addOrder(5, Side::Sell, OrderType::Limit, 1002, 60);
    printBook(book);

    std::printf("Aggressive buy 70 @ 1002 (sweeps 1001, then part of 1002):\n");
    book.addOrder(6, Side::Buy, OrderType::Limit, 1002, 70);
    printBook(book);

    std::printf("Market sell 100 (eats bids, remainder cancelled):\n");
    book.addOrder(7, Side::Sell, OrderType::Market, 0, 100);
    printBook(book);

    std::printf("Cancel order 5, then try to cancel it again:\n");
    book.cancelOrder(5);
    book.cancelOrder(5);
    printBook(book);
    return 0;
}
