#include "price_ladder_map.hpp"
#include <cmath>
#include <unordered_map>

PriceLadderMap::PriceLadderMap(double, double, double, std::size_t) {}

void PriceLadderMap::pushLevel(Level& lv, Order* o) {
    uint32_t order_idx = order_to_idx(o);
    o->next_in_level = 0xFFFFFFFFu;
    if (lv.head == 0xFFFFFFFFu) { lv.head = lv.tail = order_idx; }
    else                        { idx_to_order(lv.tail)->next_in_level = order_idx; lv.tail = order_idx; }
    lv.depth += o->remaining;
}

Order* PriceLadderMap::popLevel(Level& lv) {
    if (lv.head == 0xFFFFFFFFu) return nullptr;
    Order* o = idx_to_order(lv.head);
    lv.head = o->next_in_level;
    if (lv.head == 0xFFFFFFFFu) lv.tail = 0xFFFFFFFFu;
    lv.depth -= o->remaining;
    return o;
}

void PriceLadderMap::insert(Order* order) {
    order_price_[order->id] = order->price_cents;
    if (order->side == Side::BUY)
        pushLevel(bids_[order->price_cents], order);
    else
        pushLevel(asks_[order->price_cents], order);
}

template<typename F>
bool PriceLadderMap::cancel(uint64_t order_id, F reclaim) {
    auto pit = order_price_.find(order_id);
    if (pit == order_price_.end()) return false;
    double price = pit->second;
    order_price_.erase(pit);

    auto tryRemove = [&](auto& book) -> bool {
        auto it = book.find(price);
        if (it == book.end()) return false;
        Level& lv = it->second;
        uint32_t prev_idx = 0xFFFFFFFFu;
        uint32_t cur_idx = lv.head;
        while (cur_idx != 0xFFFFFFFFu) {
            Order* cur = idx_to_order(cur_idx);
            if (cur->id == order_id) {
                Order* o = cur;
                uint32_t next_idx = o->next_in_level;
                if (prev_idx != 0xFFFFFFFFu) {
                    idx_to_order(prev_idx)->next_in_level = next_idx;
                } else {
                    lv.head = next_idx;
                }
                // Fix tail: if we removed the last node, find new tail by traversing
                if (next_idx == 0xFFFFFFFFu) {
                    // find new tail
                    uint32_t t_idx = lv.head;
                    lv.tail = 0xFFFFFFFFu;
                    while (t_idx != 0xFFFFFFFFu) { lv.tail = t_idx; t_idx = idx_to_order(t_idx)->next_in_level; }
                }
                lv.depth -= o->remaining;
                o->status = OrderStatus::CANCELLED;
                if constexpr (!std::is_null_pointer_v<std::decay_t<decltype(reclaim)>>)
                    reclaim(o);
                if (lv.head == 0xFFFFFFFFu) book.erase(it);
                return true;
            }
            prev_idx = cur_idx;
            cur_idx = cur->next_in_level;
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
        Order* bid = (bid_lv.head != 0xFFFFFFFFu) ? idx_to_order(bid_lv.head) : nullptr;
        Order* ask = (ask_lv.head != 0xFFFFFFFFu) ? idx_to_order(ask_lv.head) : nullptr;

        int32_t qty = std::min(bid->remaining, ask->remaining);
        Trade t;
        t.price_cents   = ask->price_cents;
        t.quantity      = qty;
        t.buyer_id      = bid->trader_id;
        t.seller_id     = ask->trader_id;
        std::memcpy(t.symbol, bid->symbol, 8);
        t.timestamp_ns  = bid->timestamp_ns;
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
            if (bid_lv.head == 0xFFFFFFFFu) bids_.erase(bid_it);
        }
        if (ask->remaining == 0) {
            popLevel(ask_lv);
            order_price_.erase(ask->id);
            ask->status = OrderStatus::FILLED;
            if constexpr (!std::is_null_pointer_v<std::decay_t<F>>) on_filled(ask);
            if (ask_lv.head == 0xFFFFFFFFu) asks_.erase(ask_it);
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
            Order* resting = (lv.head != 0xFFFFFFFFu) ? idx_to_order(lv.head) : nullptr;
            if (!resting) break;

            int32_t qty = std::min(aggressor->remaining, resting->remaining);
            Trade t;
            t.price_cents   = resting->price_cents;
            t.quantity      = qty;
            t.buyer_id      = is_buy ? aggressor->trader_id : resting->trader_id;
            t.seller_id     = is_buy ? resting->trader_id  : aggressor->trader_id;
            std::memcpy(t.symbol, aggressor->symbol, 8);
            t.timestamp_ns  = aggressor->timestamp_ns;
            trades.push_back(t);

            aggressor->remaining -= qty;
            resting->remaining   -= qty;
            lv.depth             -= qty;

            if (resting->remaining == 0) {
                popLevel(lv);
                order_price_.erase(resting->id);
                resting->status = OrderStatus::FILLED;
                if constexpr (!std::is_null_pointer_v<std::decay_t<F>>) on_filled(resting);
                if (lv.head == 0xFFFFFFFFu) book.erase(it);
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
