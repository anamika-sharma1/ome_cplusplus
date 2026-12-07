// Benchmark: replays a pre-generated, realistic order flow through the book.
//
// The flow is generated before timing starts, so random number generation
// and allocation never pollute the measurement. Two passes are run:
//   1. Throughput: the whole stream untimed per-op, measured end to end.
//   2. Latency:    each operation timed individually (adds ~20ns of clock
//                  overhead per op; see README for rdtsc).
//
// For stable numbers, pin to an isolated core:   taskset -c 2 ./lob_bench

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#include "lob/order_book.hpp"

using namespace lob;
using Clock = std::chrono::steady_clock;

struct CountingListener {
    std::uint64_t trades = 0, tradedQty = 0, cancels = 0, rejects = 0;
    void onTrade(const Trade& t) { ++trades; tradedQty += static_cast<std::uint64_t>(t.qty); }
    void onCancel(OrderId, Qty) { ++cancels; }
    void onReject(OrderId, RejectReason) { ++rejects; }
};

enum class OpKind : std::uint8_t { Add, Cancel, Modify };

struct Op {
    OpKind    kind;
    Side      side;
    OrderType type;
    OrderId   id;
    Price     price;
    Qty       qty;
};

constexpr Price kMinPrice = 1;
constexpr Price kMaxPrice = 20000;
constexpr Price kStartMid = 10000;

struct Flow {
    std::vector<Op> ops;
    OrderId         maxId = 0;
    std::size_t     adds  = 0;
};

// Order flow mix (roughly modelled on real equity markets, where most
// messages are passive adds and cancels, not trades):
//   55% passive/aggressive limit adds near a random-walking mid price
//    5% market or IOC orders
//   35% cancels of recently added orders
//    5% modifies
static Flow generate(std::size_t n, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    std::uniform_int_distribution<int> pct(0, 99);
    std::uniform_int_distribution<int> qtyDist(1, 100);
    std::uniform_int_distribution<int> offsetDist(0, 20);
    std::uniform_int_distribution<int> crossDist(1, 3);
    std::uniform_int_distribution<std::size_t> recentDist(0, 4999);

    Flow f;
    f.ops.reserve(n);
    std::vector<OrderId> issued;
    issued.reserve(n);

    OrderId nextId = 1;
    Price mid = kStartMid;

    auto pickRecent = [&]() {
        std::size_t back = recentDist(rng) % issued.size();
        return issued[issued.size() - 1 - back];
    };

    for (std::size_t i = 0; i < n; ++i) {
        if (pct(rng) < 10) mid += (pct(rng) < 50) ? -1 : 1;
        mid = std::clamp(mid, kMinPrice + 200, kMaxPrice - 200);

        const int r = pct(rng);
        const Side side = pct(rng) < 50 ? Side::Buy : Side::Sell;
        const Qty qty = qtyDist(rng);

        if (r < 55 || issued.empty()) {
            Price p;
            if (pct(rng) < 10) {  // aggressive: crosses the spread
                p = side == Side::Buy ? mid + crossDist(rng) : mid - crossDist(rng);
            } else {              // passive: rests behind the spread
                const int off = offsetDist(rng);
                p = side == Side::Buy ? mid - 1 - off : mid + 1 + off;
            }
            f.ops.push_back({OpKind::Add, side, OrderType::Limit, nextId, p, qty});
            issued.push_back(nextId++);
            ++f.adds;
        } else if (r < 60) {
            const bool market = pct(rng) < 50;
            const Price p = side == Side::Buy ? mid + crossDist(rng) : mid - crossDist(rng);
            f.ops.push_back({OpKind::Add, side, market ? OrderType::Market : OrderType::IOC,
                             nextId++, p, qty});
        } else if (r < 95) {
            f.ops.push_back({OpKind::Cancel, side, OrderType::Limit, pickRecent(), 0, 0});
        } else {
            const Price p = mid + offsetDist(rng) - 10;
            f.ops.push_back({OpKind::Modify, side, OrderType::Limit, pickRecent(), p, qty});
        }
    }
    f.maxId = nextId;
    return f;
}

template <typename Book>
static inline void apply(Book& book, const Op& op) {
    switch (op.kind) {
        case OpKind::Add:    book.addOrder(op.id, op.side, op.type, op.price, op.qty); break;
        case OpKind::Cancel: book.cancelOrder(op.id); break;
        case OpKind::Modify: book.modifyOrder(op.id, op.price, op.qty); break;
    }
}

static double percentile(std::vector<std::uint32_t>& v, double p) {
    if (v.empty()) return 0;
    const std::size_t k = static_cast<std::size_t>(p * static_cast<double>(v.size() - 1));
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
    return v[k];
}

static void printLatency(const char* label, std::vector<std::uint32_t>& v) {
    if (v.empty()) return;
    const double p50  = percentile(v, 0.50);
    const double p90  = percentile(v, 0.90);
    const double p99  = percentile(v, 0.99);
    const double p999 = percentile(v, 0.999);
    const double max  = *std::max_element(v.begin(), v.end());
    std::printf("  %-8s n=%-9zu p50=%5.0f  p90=%5.0f  p99=%5.0f  p99.9=%6.0f  max=%8.0f ns\n",
                label, v.size(), p50, p90, p99, p999, max);
}

int main(int argc, char** argv) {
    const std::size_t n = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 5'000'000;

    std::printf("Generating %zu operations...\n", n);
    const Flow flow = generate(n, 42);

    // ---------------------------------------------------------- throughput
    {
        CountingListener L;
        OrderBook<CountingListener> book(kMinPrice, kMaxPrice, flow.maxId, flow.adds, L);

        const auto t0 = Clock::now();
        for (const Op& op : flow.ops) apply(book, op);
        const auto t1 = Clock::now();

        const double secs = std::chrono::duration<double>(t1 - t0).count();
        std::printf("\nThroughput\n");
        std::printf("  %.2f M ops/sec   (%.1f ns/op average)\n",
                    static_cast<double>(n) / secs / 1e6, secs * 1e9 / static_cast<double>(n));
        std::printf("  trades=%llu  tradedQty=%llu  cancels=%llu  rejects=%llu  resting=%zu\n",
                    (unsigned long long)L.trades, (unsigned long long)L.tradedQty,
                    (unsigned long long)L.cancels, (unsigned long long)L.rejects,
                    book.restingOrders());
        std::printf("  (rejects are mostly cancels of orders that already filled)\n");
    }

    // ------------------------------------------------------------- latency
    {
        CountingListener L;
        OrderBook<CountingListener> book(kMinPrice, kMaxPrice, flow.maxId, flow.adds, L);

        std::vector<std::uint32_t> all, adds, cancels, modifies;
        all.reserve(n); adds.reserve(n); cancels.reserve(n); modifies.reserve(n);

        for (const Op& op : flow.ops) {
            const auto t0 = Clock::now();
            apply(book, op);
            const auto t1 = Clock::now();
            const auto ns = static_cast<std::uint32_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
            all.push_back(ns);
            switch (op.kind) {
                case OpKind::Add:    adds.push_back(ns); break;
                case OpKind::Cancel: cancels.push_back(ns); break;
                case OpKind::Modify: modifies.push_back(ns); break;
            }
        }

        std::printf("\nLatency per operation (includes ~20ns clock overhead)\n");
        printLatency("all", all);
        printLatency("add", adds);
        printLatency("cancel", cancels);
        printLatency("modify", modifies);
    }
    return 0;
}
