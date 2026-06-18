// matchbox bench — throughput and per-order latency of submit() under a mixed,
// realistic workload (resting limits around a moving mid, plus crossing orders).
// Zero dependencies: timing via std::chrono, percentiles via a sorted sample.
#include "matchbox/order_book.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

using namespace mb;
using clk = std::chrono::steady_clock;

namespace {

// Counts events without allocating, so we measure the engine, not the sink.
struct CountSink : EventSink {
    std::uint64_t trades = 0, accepts = 0;
    void on_trade(const Trade&) override { ++trades; }
    void on_accept(OrderId, Side, Price, Qty) override { ++accepts; }
};

struct Cmd {
    OrderId id;
    Side    side;
    OrdType type;
    Price   price;
    Qty     qty;
};

double pct(const std::vector<double>& sorted, double p) {
    if (sorted.empty()) return 0.0;
    auto idx = static_cast<std::size_t>(p / 100.0 * (sorted.size() - 1));
    return sorted[idx];
}

} // namespace

int main(int argc, char** argv) {
    const int N = (argc > 1) ? std::atoi(argv[1]) : 2'000'000;

    // Pre-generate the workload so generation cost stays out of the timed loop.
    std::mt19937_64                    rng(0xBEEF);
    std::normal_distribution<double>   mid_walk(0.0, 1.5);
    std::uniform_int_distribution<int> qd(1, 100);
    std::uniform_int_distribution<int> sp(-6, 6);
    std::uniform_real_distribution<double> tp(0.0, 1.0);

    std::vector<Cmd> cmds;
    cmds.reserve(static_cast<std::size_t>(N));
    double mid = 10'000.0;
    for (int i = 0; i < N; ++i) {
        mid += mid_walk(rng);
        const Side  side  = (rng() & 1) ? Side::Buy : Side::Sell;
        const Price price = static_cast<Price>(mid) + sp(rng);
        const Qty   qty   = static_cast<Qty>(qd(rng));
        // ~20% aggressive IOC (generates trades), the rest passive limits.
        const OrdType type = (tp(rng) < 0.20) ? OrdType::Ioc : OrdType::Limit;
        cmds.push_back(Cmd{static_cast<OrderId>(i + 1), side, type, price, qty});
    }

    OrderBook ob;
    CountSink sink;

    // Latency sample (timing every op skews throughput, so sample 1 in 8).
    std::vector<double> lat_ns;
    lat_ns.reserve(static_cast<std::size_t>(N) / 8 + 1);

    const auto t0 = clk::now();
    for (int i = 0; i < N; ++i) {
        const auto& c = cmds[static_cast<std::size_t>(i)];
        if ((i & 7) == 0) {
            const auto s = clk::now();
            ob.submit(c.id, c.side, c.type, c.price, c.qty, sink);
            const auto e = clk::now();
            lat_ns.push_back(std::chrono::duration<double, std::nano>(e - s).count());
        } else {
            ob.submit(c.id, c.side, c.type, c.price, c.qty, sink);
        }
    }
    const auto t1 = clk::now();

    const double secs = std::chrono::duration<double>(t1 - t0).count();
    std::sort(lat_ns.begin(), lat_ns.end());

    std::printf("matchbox benchmark\n");
    std::printf("  orders submitted : %d\n", N);
    std::printf("  trades printed   : %llu\n", (unsigned long long)sink.trades);
    std::printf("  resting accepts  : %llu\n", (unsigned long long)sink.accepts);
    std::printf("  still resting    : %zu\n", ob.resting_count());
    std::printf("  wall time        : %.3f s\n", secs);
    std::printf("  throughput       : %.2f M orders/s\n", N / secs / 1e6);
    std::printf("  latency  p50     : %.0f ns\n", pct(lat_ns, 50));
    std::printf("  latency  p90     : %.0f ns\n", pct(lat_ns, 90));
    std::printf("  latency  p99     : %.0f ns\n", pct(lat_ns, 99));
    std::printf("  latency  p99.9   : %.0f ns\n", pct(lat_ns, 99.9));
    return 0;
}
