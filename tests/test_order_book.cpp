#include "matchbox/order_book.hpp"
#include "mini_test.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>
#include <vector>

using namespace mb;

// A sink that records every event so tests can assert on outcomes.
struct Recorder : EventSink {
    std::vector<Trade> trades;
    Qty                rested = 0, traded = 0, cancelled = 0, unfilled = 0;
    int                rejects = 0;

    void on_accept(OrderId, Side, Price, Qty q) override { rested += q; }
    void on_trade(const Trade& t) override {
        trades.push_back(t);
        traded += t.qty;
    }
    void on_cancel(OrderId, Qty q) override { cancelled += q; }
    void on_unfilled(OrderId, Qty q) override { unfilled += q; }
    void on_reject(OrderId, RejectReason) override { ++rejects; }
};

static Qty book_quantity(const OrderBook& ob) {
    Qty  q   = 0;
    auto big = std::numeric_limits<std::size_t>::max();
    for (const auto& d : ob.depth(Side::Buy, big)) q += d.qty;
    for (const auto& d : ob.depth(Side::Sell, big)) q += d.qty;
    return q;
}

TEST(resting_orders_set_top_of_book) {
    OrderBook ob;
    ob.submit(1, Side::Buy, OrdType::Limit, 100, 10);
    ob.submit(2, Side::Sell, OrdType::Limit, 105, 7);
    CHECK(ob.best_bid().value() == 100);
    CHECK(ob.best_ask().value() == 105);
    CHECK_EQ(ob.qty_at(Side::Buy, 100), Qty{10});
    CHECK_EQ(ob.resting_count(), std::size_t{2});
    ob.check_invariants();
}

TEST(full_and_partial_fills) {
    OrderBook ob;
    Recorder  r;
    ob.submit(1, Side::Sell, OrdType::Limit, 100, 10, r);  // rests
    ob.submit(2, Side::Buy, OrdType::Limit, 100, 4, r);    // takes 4 @ 100
    CHECK_EQ(r.trades.size(), std::size_t{1});
    CHECK_EQ(r.trades[0].price, Price{100});
    CHECK_EQ(r.trades[0].qty, Qty{4});
    CHECK_EQ(r.trades[0].maker, OrderId{1});
    CHECK_EQ(r.trades[0].taker, OrderId{2});
    CHECK_EQ(ob.qty_at(Side::Sell, 100), Qty{6});  // 6 left resting
    CHECK(!ob.best_bid().has_value());             // buy was fully consumed, didn't rest
    ob.check_invariants();
}

TEST(execution_prints_at_resting_price) {
    OrderBook ob;
    Recorder  r;
    ob.submit(1, Side::Sell, OrdType::Limit, 100, 5, r);   // passive ask @ 100
    ob.submit(2, Side::Buy, OrdType::Limit, 110, 5, r);    // aggressive bid up to 110
    CHECK_EQ(r.trades.size(), std::size_t{1});
    CHECK_EQ(r.trades[0].price, Price{100});               // price improvement for the taker
    ob.check_invariants();
}

TEST(time_priority_is_fifo_within_a_level) {
    OrderBook ob;
    Recorder  r;
    ob.submit(1, Side::Buy, OrdType::Limit, 100, 5, r);  // first in
    ob.submit(2, Side::Buy, OrdType::Limit, 100, 5, r);  // second in
    ob.submit(3, Side::Sell, OrdType::Limit, 100, 6, r); // hits 5 from #1, then 1 from #2
    CHECK_EQ(r.trades.size(), std::size_t{2});
    CHECK_EQ(r.trades[0].maker, OrderId{1});
    CHECK_EQ(r.trades[0].qty, Qty{5});
    CHECK_EQ(r.trades[1].maker, OrderId{2});
    CHECK_EQ(r.trades[1].qty, Qty{1});
    ob.check_invariants();
}

TEST(price_priority_sweeps_best_levels_first) {
    OrderBook ob;
    Recorder  r;
    ob.submit(1, Side::Sell, OrdType::Limit, 102, 5, r);
    ob.submit(2, Side::Sell, OrdType::Limit, 100, 5, r);  // better ask
    ob.submit(3, Side::Sell, OrdType::Limit, 101, 5, r);
    ob.submit(4, Side::Buy, OrdType::Market, 0, 12, r);   // sweep
    CHECK_EQ(r.trades.size(), std::size_t{3});
    CHECK_EQ(r.trades[0].price, Price{100});
    CHECK_EQ(r.trades[1].price, Price{101});
    CHECK_EQ(r.trades[2].price, Price{102});
    CHECK_EQ(r.trades[2].qty, Qty{2});  // 12 - 5 - 5
    ob.check_invariants();
}

TEST(ioc_drops_unfilled_remainder) {
    OrderBook ob;
    Recorder  r;
    ob.submit(1, Side::Sell, OrdType::Limit, 100, 3, r);
    ob.submit(2, Side::Buy, OrdType::Ioc, 100, 10, r);  // fills 3, drops 7
    CHECK_EQ(r.traded, Qty{3});
    CHECK_EQ(r.unfilled, Qty{7});
    CHECK(!ob.best_bid().has_value());  // nothing rested
    ob.check_invariants();
}

TEST(fok_all_or_nothing) {
    OrderBook ob;
    Recorder  r;
    ob.submit(1, Side::Sell, OrdType::Limit, 100, 4, r);
    ob.submit(2, Side::Sell, OrdType::Limit, 101, 4, r);

    ob.submit(3, Side::Buy, OrdType::Fok, 101, 10, r);  // only 8 available <= 101 -> reject
    CHECK_EQ(r.rejects, 1);
    CHECK_EQ(r.traded, Qty{0});
    CHECK_EQ(ob.qty_at(Side::Sell, 100), Qty{4});  // book untouched

    ob.submit(4, Side::Buy, OrdType::Fok, 101, 8, r);  // exactly fillable -> fully trades
    CHECK_EQ(r.traded, Qty{8});
    CHECK(!ob.best_ask().has_value());
    ob.check_invariants();
}

TEST(market_with_empty_book_is_dropped) {
    OrderBook ob;
    Recorder  r;
    ob.submit(1, Side::Buy, OrdType::Market, 0, 5, r);
    CHECK_EQ(r.traded, Qty{0});
    CHECK_EQ(r.unfilled, Qty{5});
    ob.check_invariants();
}

TEST(cancel_removes_resting_and_reports) {
    OrderBook ob;
    Recorder  r;
    ob.submit(1, Side::Buy, OrdType::Limit, 100, 5, r);
    CHECK(ob.cancel(1, r));
    CHECK_EQ(r.cancelled, Qty{5});
    CHECK(!ob.contains(1));
    CHECK(!ob.cancel(1, r));   // already gone
    CHECK(!ob.cancel(999, r)); // never existed
    ob.check_invariants();
}

TEST(validation_rejects) {
    OrderBook ob;
    Recorder  r;
    CHECK(!ob.submit(1, Side::Buy, OrdType::Limit, 100, 0, r));  // zero qty
    ob.submit(2, Side::Buy, OrdType::Limit, 100, 5, r);
    CHECK(!ob.submit(2, Side::Buy, OrdType::Limit, 101, 5, r));  // duplicate resting id
    CHECK_EQ(r.rejects, 2);
    ob.check_invariants();
}

// ---- property / fuzz: invariants hold + quantity is conserved -------------
TEST(fuzz_invariants_and_conservation) {
    std::mt19937_64       rng(0xC0FFEE);
    OrderBook             ob;
    Recorder              rec;
    std::vector<OrderId>  live;  // ids we have submitted as limits (may or may not still rest)
    OrderId               next  = 1;
    const OrdType         types[] = {OrdType::Limit, OrdType::Limit, OrdType::Limit,
                                     OrdType::Ioc,   OrdType::Fok,   OrdType::Market};

    for (int i = 0; i < 40000; ++i) {
        if (!live.empty() && rng() % 4 == 0) {
            ob.cancel(live[rng() % live.size()], rec);  // often a miss; that's fine
        } else {
            const OrderId id    = next++;
            const Side    side  = (rng() & 1) ? Side::Buy : Side::Sell;
            const OrdType type  = types[rng() % 6];
            const Price   price = 1000 + static_cast<Price>(rng() % 21) - 10;  // 990..1010
            const Qty     qty   = 1 + rng() % 10;
            ob.submit(id, side, type, price, qty, rec);
            if (type == OrdType::Limit) live.push_back(id);
        }
        ob.check_invariants();
    }
    // Conservation: everything that entered the book either is still resting,
    // was matched as a maker (traded), or was explicitly cancelled.
    CHECK_EQ(book_quantity(ob), rec.rested - rec.traded - rec.cancelled);
}

// ---- determinism: identical input -> identical execution stream -----------
TEST(replay_is_deterministic) {
    auto play = [] {
        std::mt19937_64 rng(42);
        OrderBook       ob;
        Recorder        rec;
        OrderId         next = 1;
        const OrdType   types[] = {OrdType::Limit, OrdType::Ioc, OrdType::Market, OrdType::Fok};
        for (int i = 0; i < 5000; ++i) {
            const Side  side  = (rng() & 1) ? Side::Buy : Side::Sell;
            const Price price = 50 + static_cast<Price>(rng() % 11);
            const Qty   qty   = 1 + rng() % 5;
            ob.submit(next++, side, types[rng() % 4], price, qty, rec);
        }
        return rec.trades;
    };
    const auto a = play();
    const auto b = play();
    CHECK(a == b);
    CHECK(!a.empty());
}

int main() { return mb_test::run(); }
