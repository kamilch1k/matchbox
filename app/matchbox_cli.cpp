// matchbox_cli — a tiny driver that replays an order stream from stdin and
// prints the resulting events. Useful for demos and for golden/replay tests.
//
// Commands (one per line; '#' and blank lines are ignored):
//   N <id> <B|S> <LIMIT|MARKET|IOC|FOK> <price> <qty>   submit a new order
//   C <id>                                              cancel a resting order
//   B                                                   print best bid / ask
//   D <n>                                               print n depth levels per side
//
// Example:
//   N 1 S LIMIT 100 10
//   N 2 B LIMIT 101 4
//   B
#include "matchbox/order_book.hpp"

#include <cstdio>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>

using namespace mb;

namespace {

struct PrintSink : EventSink {
    void on_accept(OrderId id, Side s, Price p, Qty q) override {
        std::printf("  ACCEPT  #%llu %s rest %llu @ %lld\n",
                    (unsigned long long)id, to_string(s), (unsigned long long)q, (long long)p);
    }
    void on_trade(const Trade& t) override {
        std::printf("  TRADE   #%llu x #%llu  %llu @ %lld  (taker %s, seq %llu)\n",
                    (unsigned long long)t.taker, (unsigned long long)t.maker,
                    (unsigned long long)t.qty, (long long)t.price, to_string(t.taker_side),
                    (unsigned long long)t.seq);
    }
    void on_cancel(OrderId id, Qty q) override {
        std::printf("  CANCEL  #%llu removed %llu\n", (unsigned long long)id, (unsigned long long)q);
    }
    void on_unfilled(OrderId id, Qty q) override {
        std::printf("  UNFILLED #%llu dropped %llu\n", (unsigned long long)id, (unsigned long long)q);
    }
    void on_reject(OrderId id, RejectReason r) override {
        const char* why = r == RejectReason::ZeroQuantity         ? "zero-quantity"
                          : r == RejectReason::DuplicateId         ? "duplicate-id"
                                                                   : "fok-unfillable";
        std::printf("  REJECT  #%llu (%s)\n", (unsigned long long)id, why);
    }
};

std::optional<Side> parse_side(const std::string& s) {
    if (s == "B" || s == "BUY") return Side::Buy;
    if (s == "S" || s == "SELL") return Side::Sell;
    return std::nullopt;
}

std::optional<OrdType> parse_type(const std::string& s) {
    if (s == "LIMIT") return OrdType::Limit;
    if (s == "MARKET") return OrdType::Market;
    if (s == "IOC") return OrdType::Ioc;
    if (s == "FOK") return OrdType::Fok;
    return std::nullopt;
}

} // namespace

int main() {
    OrderBook ob;
    PrintSink sink;
    std::string line;
    int         lineno = 0;
    while (std::getline(std::cin, line)) {
        ++lineno;
        if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB && static_cast<unsigned char>(line[2]) == 0xBF)
            line.erase(0, 3);  // tolerate a leading UTF-8 BOM
        std::istringstream in(line);
        std::string        cmd;
        if (!(in >> cmd) || cmd[0] == '#') continue;

        if (cmd == "N") {
            unsigned long long id = 0, qty = 0;
            std::string        sside, stype;
            long long          price = 0;
            if (!(in >> id >> sside >> stype >> price >> qty)) {
                std::printf("  ! line %d: bad N\n", lineno);
                continue;
            }
            auto side = parse_side(sside);
            auto type = parse_type(stype);
            if (!side || !type) {
                std::printf("  ! line %d: bad side/type\n", lineno);
                continue;
            }
            ob.submit(id, *side, *type, (Price)price, (Qty)qty, sink);
        } else if (cmd == "C") {
            unsigned long long id = 0;
            if (!(in >> id)) continue;
            if (!ob.cancel((OrderId)id, sink))
                std::printf("  (no resting order #%llu)\n", id);
        } else if (cmd == "B") {
            auto bb = ob.best_bid();
            auto ba = ob.best_ask();
            std::printf("  BID %s  /  ASK %s\n",
                        bb ? std::to_string(*bb).c_str() : "-",
                        ba ? std::to_string(*ba).c_str() : "-");
        } else if (cmd == "D") {
            std::size_t n = 5;
            in >> n;
            std::printf("  -- asks --\n");
            auto asks = ob.depth(Side::Sell, n);
            for (auto it = asks.rbegin(); it != asks.rend(); ++it)
                std::printf("    %lld  x%llu (%zu)\n", (long long)it->price, (unsigned long long)it->qty, it->orders);
            std::printf("  -- bids --\n");
            for (const auto& d : ob.depth(Side::Buy, n))
                std::printf("    %lld  x%llu (%zu)\n", (long long)d.price, (unsigned long long)d.qty, d.orders);
        } else {
            std::printf("  ! line %d: unknown command '%s'\n", lineno, cmd.c_str());
        }
    }
    return 0;
}
