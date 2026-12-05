#ifndef CPPFIRST_TOKEN_BUCKET_H
#define CPPFIRST_TOKEN_BUCKET_H

#include <chrono>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include<stdexcept>

class TokenBucket {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    TokenBucket(
        double capacity,
        double refill_rate,
        TimePoint now = Clock::now())
        : capacity_(capacity),
          refill_rate_(refill_rate),
          tokens_(capacity),
          last_refill_(now) {
        if (!std::isfinite(capacity_) ||
    !std::isfinite(refill_rate_) ||
    capacity_ <= 0.0 ||
    refill_rate_ < 0.0) {
            throw std::invalid_argument("Invalid token bucket configuration");
    }
    }

    [[nodiscard]]
    bool try_consume(TimePoint now = Clock::now()) {
        refill(now);

        if (tokens_ < 1.0) {
            return false;
        }

        tokens_ -= 1.0;
        return true;
    }

private:
    double capacity_;
    double refill_rate_;
    double tokens_;
    TimePoint last_refill_;

    void refill(TimePoint now) {
        if (now <= last_refill_) {
            return;
        }

        const double elapsed_seconds =
            std::chrono::duration<double>(now - last_refill_).count();

        tokens_ = std::min(
            capacity_,
            tokens_ + elapsed_seconds * refill_rate_);

        last_refill_ = now;
    }
};

#endif // CPPFIRST_TOKEN_BUCKET_H
