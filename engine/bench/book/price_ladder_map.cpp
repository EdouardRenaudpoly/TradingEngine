#include "price_ladder_map.hpp"
#include <cmath>
#include <unordered_map>

PriceLadderMap::PriceLadderMap(double, double, double, std::size_t) {}

void PriceLadderMap::pushLevel(Level& lv, Order* o) {
    o->next = nullptr;
    if (!lv.head) { lv.head = lv.tail = o; }
    else          { lv.tail->next = o; lv.tail = o; }
    lv.depth += o->remaining;
}

Order* PriceLadderMap::popLevel(Level& lv) {
    Order* o = lv.head;
    if (o) {
        lv.head = o->next;
        if (!lv.head) lv.tail = nullptr;
        lv.depth -= o->remaining;
    }
    return o;
}

void PriceLadderMap::insert(Order* order) {
    order_price_[order->id] = order->price;
    if (order->side == Side::BUY)
        pushLevel(bids_[order->price], order);
    else
        pushLevel(asks_[order->price], order);
}

bool PriceLadderMap::cancel(uint64_t order_id, auto reclaim) {
    auto pit = order_price_.find(order_id);
    if (pit == order_price_.end()) return false;
    double price = pit->second;
    order_price_.erase(pit);

    auto tryRemove = [&](auto& book) -> bool {
        auto it = book.find(price);
        if (it == book.end()) return false;
        Level& lv = it->second;
        Order** cur = &lv.head;
        while (*cur) {
            if ((*cur)->id == order_id) {
                Order* o = *cur;
                *cur = o->next;
                // Fix tail: if we removed the last node, find new tail by traversing
                if (!*cur) {
                    // find new tail
                    Order* t = lv.head;
                    lv.tail = nullptr;
                    while (t) { lv.tail = t; t = t->next; }
                }
                lv.depth -= o->remaining;
                o->status = OrderStatus::CANCELLED;
                if constexpr (!std::is_null_pointer_v<std::decay_t<decltype(reclaim)>>)
                    reclaim(o);
                if (lv.head == nullptr) book.erase(it);
                return true;
            }
            cur = &(*cur)->next;
        }
        return false;
    };

    return tryRemove(bids_) || tryRemove(asks_);
}

bool PriceLadderMap::canFill(Side side, double price, int32_t qty) const noexcept {
    int32_t avail = 0;
    if (side == Side::BUY) {
        for (auto& [p, lv] : asks_) {
            if (p > price) break;
            avail += lv.depth;
            if (avail >= qty) return true;
        }
    } else {
        for (auto& [p, lv] : bids_) {
            if (p < price) break;
            avail += lv.depth;
            if (avail >= qty) return true;
        }
    }
    return avail >= qty;
}

template<typename F>
std::vector<Trade> PriceLadderMap::match(F on_filled) {
    std::vector<Trade> trades;
    while (!bids_.empty() && !asks_.empty()) {
        auto bid_it = bids_.begin();
        auto ask_it = asks_.begin();
        if (bid_it->first < ask_it->first) break;

        Level& bid_lv = bid_it->second;
        Level& ask_lv = ask_it->second;
        Order* bid = bid_lv.head;
        Order* ask = ask_lv.head;

        int32_t qty = std::min(bid->remaining, ask->remaining);
        Trade t;
        t.price     = ask->price;
        t.quantity  = qty;
        t.buyer_id  = bid->trader_id;
        t.seller_id = ask->trader_id;
        std::memcpy(t.symbol, bid->symbol, 8);
        t.timestamp_ns = bid->timestamp_ns;
        trades.push_back(t);

        bid->remaining -= qty;
        ask->remaining -= qty;
        bid_lv.depth   -= qty;
        ask_lv.depth   -= qty;

        if (bid->remaining == 0) {
            popLevel(bid_lv);
            order_price_.erase(bid->id);
            bid->status = OrderStatus::FILLED;
            if constexpr (!std::is_null_pointer_v<std::decay_t<F>>) on_filled(bid);
            if (bid_lv.head == nullptr) bids_.erase(bid_it);
        }
        if (ask->remaining == 0) {
            popLevel(ask_lv);
            order_price_.erase(ask->id);
            ask->status = OrderStatus::FILLED;
            if constexpr (!std::is_null_pointer_v<std::decay_t<F>>) on_filled(ask);
            if (ask_lv.head == nullptr) asks_.erase(ask_it);
        }
    }
    return trades;
}

template<typename F>
std::vector<Trade> PriceLadderMap::matchMarket(Order* aggressor, F on_filled) {
    std::vector<Trade> trades;
    bool is_buy = (aggressor->side == Side::BUY);

    auto matchAgainst = [&](auto& book) {
        while (aggressor->remaining > 0 && !book.empty()) {
            auto it    = book.begin();
            Level& lv  = it->second;
            Order* resting = lv.head;

            int32_t qty = std::min(aggressor->remaining, resting->remaining);
            Trade t;
            t.price       = resting->price;
            t.quantity    = qty;
            t.buyer_id    = is_buy ? aggressor->trader_id : resting->trader_id;
            t.seller_id   = is_buy ? resting->trader_id  : aggressor->trader_id;
            std::memcpy(t.symbol, aggressor->symbol, 8);
            t.timestamp_ns = aggressor->timestamp_ns;
            trades.push_back(t);

            aggressor->remaining -= qty;
            resting->remaining   -= qty;
            lv.depth             -= qty;

            if (resting->remaining == 0) {
                popLevel(lv);
                order_price_.erase(resting->id);
                resting->status = OrderStatus::FILLED;
                if constexpr (!std::is_null_pointer_v<std::decay_t<F>>) on_filled(resting);
                if (lv.head == nullptr) book.erase(it);
            }
        }
    };

    if (is_buy)
        matchAgainst(asks_);
    else
        matchAgainst(bids_);

    return trades;
}

PriceLadderMap::Snapshot PriceLadderMap::snapshot() const noexcept {
    Snapshot s;
    if (!bids_.empty()) { s.best_bid = bids_.begin()->first;  s.bid_depth = bids_.begin()->second.depth; }
    if (!asks_.empty()) { s.best_ask = asks_.begin()->first; s.ask_depth = asks_.begin()->second.depth; }
    return s;
}

// Explicit instantiations for template methods
template std::vector<Trade> PriceLadderMap::match<std::nullptr_t>(std::nullptr_t);
template std::vector<Trade> PriceLadderMap::matchMarket<std::nullptr_t>(Order*, std::nullptr_t);
