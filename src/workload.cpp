#include "orderbook/workload.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

#include "orderbook/events.hpp"

namespace orderbook {

class WorkloadGenerator::Impl {
public:
    explicit Impl(const WorkloadParams& p)
        : params_(p),
          rng_(p.seed),
          price_dist_(static_cast<double>(p.mid_price), p.price_stddev),
          qty_dist_(1.0 / std::max(1e-9, p.qty_mean)),
          // Discrete dist over the four NEW types in the order
          // {Limit, Market, IOC, FOK}.
          new_type_dist_({
              p.new_limit_weight,
              p.new_market_weight,
              p.new_ioc_weight,
              p.new_fok_weight,
          }),
          recent_(p.target_live_orders, 0) {
        if (recent_.empty()) recent_.resize(1, 0);  // avoid div-by-zero
    }

    std::optional<InputMessage> next() {
        if (emitted_ >= params_.message_count) return std::nullopt;
        ++emitted_;

        if (recent_size_ == 0 || want_new()) {
            return make_new();
        }
        // Removing from pool. Mostly CANCEL, sometimes MODIFY.
        if (uniform01() < params_.modify_ratio) {
            return make_modify();
        }
        return make_cancel();
    }

    [[nodiscard]] std::size_t emitted() const noexcept { return emitted_; }
    [[nodiscard]] const WorkloadParams& params() const noexcept { return params_; }

private:
    // Cancel pressure rises linearly with pool occupancy so the pool stays
    // near target. At pool=0: always NEW. At pool=2*target: always CANCEL.
    // At pool=target: 50/50 — yields the steady-state ~95% cancel ratio
    // PRD §7 calls for, because nearly every NEW eventually gets matched
    // with a CANCEL before it fills.
    bool want_new() noexcept {
        const double target = static_cast<double>(recent_.size());
        const double cancel_prob =
            std::min(1.0, static_cast<double>(recent_size_) / (2.0 * target));
        return uniform01() >= cancel_prob;
    }

    InputMessage make_new() {
        const Side side = side_dist_(rng_) ? Side::Buy : Side::Sell;
        const Price price = sample_price();
        const Quantity qty = sample_qty();
        const OrderId id = next_id_++;

        OrderType type = OrderType::Limit;
        switch (new_type_dist_(rng_)) {
            case 0: type = OrderType::Limit;  break;
            case 1: type = OrderType::Market; break;
            case 2: type = OrderType::Ioc;    break;
            case 3: type = OrderType::Fok;    break;
            default: break;
        }

        // Only Limit and (rarely) Stop/StopLimit actually rest, so only those
        // belong in the recent-IDs pool used for future cancels. Market/IOC/FOK
        // never rest — adding them would inflate the pool and cause many
        // UnknownOrderId rejects that don't reflect real workload behavior.
        if (type == OrderType::Limit) push_recent(id);

        return NewOrder{
            .order_id    = id,
            .side        = side,
            .type        = type,
            .price       = price,
            .limit_price = 0,
            .qty         = qty,
        };
    }

    InputMessage make_cancel() {
        return CancelRequest{.order_id = pop_recent_random()};
    }

    InputMessage make_modify() {
        return ModifyRequest{
            .order_id  = pop_recent_random(),
            .new_price = sample_price(),
            .new_qty   = sample_qty(),
        };
    }

    Price sample_price() {
        // Round to nearest tick; clamp to >=1 so validation never rejects
        // a generated price.
        const double p = std::round(price_dist_(rng_));
        return p < 1.0 ? Price{1} : static_cast<Price>(p);
    }

    Quantity sample_qty() {
        const double q = qty_dist_(rng_);
        const auto floored = static_cast<std::uint64_t>(q);
        return Quantity{floored + 1};
    }

    double uniform01() {
        return uniform_dist_(rng_);
    }

    void push_recent(OrderId id) noexcept {
        recent_[recent_head_] = id;
        recent_head_ = (recent_head_ + 1) % recent_.size();
        if (recent_size_ < recent_.size()) ++recent_size_;
    }

    // Pick a random live id and remove it from the pool. Returns 0 if the
    // pool is empty (caller is responsible for never calling in that state).
    OrderId pop_recent_random() {
        if (recent_size_ == 0) return 0;
        std::uniform_int_distribution<std::size_t> pick(0, recent_size_ - 1);
        const std::size_t off  = pick(rng_);
        // Index into the live window. The window logically ends at recent_head_
        // and starts recent_size_ entries earlier.
        const std::size_t start =
            (recent_head_ + recent_.size() - recent_size_) % recent_.size();
        const std::size_t idx  = (start + off) % recent_.size();
        const OrderId id = recent_[idx];

        // Swap-pop with the most-recent live slot to keep the window dense.
        const std::size_t last_idx =
            (recent_head_ + recent_.size() - 1) % recent_.size();
        recent_[idx] = recent_[last_idx];
        recent_head_ = last_idx;
        --recent_size_;
        return id;
    }

    WorkloadParams                          params_;
    std::mt19937_64                         rng_;
    std::normal_distribution<double>        price_dist_;
    std::exponential_distribution<double>   qty_dist_;
    std::bernoulli_distribution             side_dist_{0.5};
    std::uniform_real_distribution<double>  uniform_dist_{0.0, 1.0};
    std::discrete_distribution<int>         new_type_dist_;

    std::vector<OrderId> recent_;
    std::size_t          recent_head_{0};
    std::size_t          recent_size_{0};
    OrderId              next_id_{1};
    std::size_t          emitted_{0};
};

WorkloadGenerator::WorkloadGenerator(const WorkloadParams& params)
    : impl_(std::make_unique<Impl>(params)) {}

WorkloadGenerator::~WorkloadGenerator() = default;

std::optional<InputMessage> WorkloadGenerator::next() { return impl_->next(); }

std::size_t WorkloadGenerator::stream(
    const std::function<void(const InputMessage&)>& cb) {
    std::size_t n = 0;
    while (auto m = impl_->next()) {
        cb(*m);
        ++n;
    }
    return n;
}

std::size_t WorkloadGenerator::emitted() const noexcept { return impl_->emitted(); }
const WorkloadParams& WorkloadGenerator::params() const noexcept {
    return impl_->params();
}

}  // namespace orderbook
