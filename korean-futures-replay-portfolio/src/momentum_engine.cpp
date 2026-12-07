#include "momentum_engine.hpp"

#include <cmath>
#include <deque>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace futures {
namespace {

struct CloseBar {
    Tick time;
    double close;
};

double sample_stddev(const std::vector<double>& samples, double mean) {
    double squared = 0;
    for (double value : samples) {
        squared += (value - mean) * (value - mean);
    }
    return std::sqrt(squared / static_cast<double>(samples.size() - 1));
}

std::string_view crossing(double before, double value, double threshold) {
    if (before <= threshold && value > threshold) {
        return buy;
    }
    if (before >= -threshold && value < -threshold) {
        return sell;
    }
    return {};
}

bool z_passes(std::string_view side, double z, double roc) {
    return side == buy ? z >= 1 && roc > 0 : side == sell && z <= -1 && roc < 0;
}

class MomentumSeries {
public:
    MomentumSeries(int minutes, const Run& run)
        : minutes_(minutes), period_(run.lookback_minutes / minutes), threshold_(run.threshold) {}

    std::optional<Signal> process(const std::deque<CloseBar>& bars, Tick now) {
        // Replay provides completed bars only. The provisional next bar has
        // already been excluded, just as in the legacy server-bar collector.
        const auto required = static_cast<std::size_t>(period_ + 2);
        if (bars.size() < required) {
            value_.reset();
            initialized_ = false;
            return std::nullopt;
        }
        const std::size_t last = bars.size() - 1;
        const Tick interval = minutes_ * minute;
        for (std::size_t i = last - period_; i <= last; ++i) {
            if (bars[i].time - bars[i - 1].time != interval) {
                value_.reset();
                initialized_ = false;
                return std::nullopt;
            }
        }
        const auto& latest = bars[last];
        const double current = (latest.close / bars[last - period_].close - 1) * 100;
        const double before = (bars[last - 1].close / bars[last - 1 - period_].close - 1) * 100;
        if (!std::isfinite(current) || !std::isfinite(before)) {
            throw std::runtime_error("ROC calculation overflow");
        }
        stale_ = now - latest.time > (minutes_ * 2 + 1) * minute;
        if (initialized_ && latest.time <= last_bar_) {
            return std::nullopt;
        }
        const bool seed = !initialized_ || latest.time - last_bar_ != interval;
        initialized_ = true;
        last_bar_ = latest.time;
        value_ = current;
        if (seed || stale_) {
            return std::nullopt;
        }
        const auto side = crossing(before, current, threshold_);
        if (side.empty()) {
            return std::nullopt;
        }
        Signal signal;
        signal.minutes = minutes_;
        signal.period = period_;
        signal.threshold = threshold_;
        signal.side = side;
        signal.bar_kst = latest.time;
        signal.close = latest.close;
        signal.before = before;
        signal.roc = current;
        return signal;
    }

    bool ready() const { return value_.has_value() && !stale_; }

private:
    int minutes_;
    int period_;
    double threshold_;
    bool initialized_ = false;
    bool stale_ = false;
    Tick last_bar_ = 0;
    std::optional<double> value_;
};

class ZReference {
public:
    explicit ZReference(int lookback) : lookback_(static_cast<std::size_t>(lookback)) {}

    void add(const CloseBar& bar) {
        if (!closes_.empty() && bar.time - closes_.back().time != minute) {
            throw std::runtime_error("Z-score requires contiguous closes");
        }
        closes_.push_back(bar);
        if (closes_.size() > lookback_ + 1) {
            closes_.pop_front();
        }
        bar_ = bar;
        value.reset();
        warm = false;
        if (closes_.size() <= lookback_) {
            return;
        }
        roc = (bar.close / closes_.front().close - 1) * 100;
        if (past_.size() == z_window) {
            warm = true;
            reference_start_ = past_.front().time;
            reference_end_ = past_.back().time;
            std::vector<double> samples;
            for (const auto& sample : past_) {
                samples.push_back(sample.close);
            }
            mean_ = std::accumulate(samples.begin(), samples.end(), 0.0) / z_window;
            stddev_ = sample_stddev(samples, mean_);
            if (stddev_ >= z_std_floor) {
                value = (roc - mean_) / stddev_;
            }
        }
        // Current ROC joins the reference only after its score is calculated.
        past_.push_back({bar.time, roc});
        if (past_.size() > z_window) {
            past_.pop_front();
        }
    }

    json context() const {
        return {{"Value", value.value()}, {"Mean", mean_}, {"StdDev", stddev_}, {"RocPct", roc},
                {"ReferenceCount", z_window}, {"Threshold", z_threshold}, {"StdFloor", z_std_floor},
                {"BarKst", bar_.time}, {"ReferenceStartKst", reference_start_},
                {"ReferenceEndKst", reference_end_}};
    }

    double close() const { return bar_.close; }

    json select(std::string_view side, bool ema_passed) const {
        bool passed = value && z_passes(side, *value, roc);
        const char* reason;
        if (!ema_passed) {
            reason = "EMA 추세 불일치";
        } else if (!value) {
            reason = "Z 변동성 부족/준비";
        } else if (!passed) {
            reason = "Z 방향 또는 강도 부족";
        } else {
            reason = "EMA 추세 + Z 강도 통과";
        }
        return {{"Passed", ema_passed && passed}, {"Z", value ? context() : json{}}, {"Reason", reason}};
    }

    bool warm = false;
    double roc = 0;
    std::optional<double> value;

private:
    std::size_t lookback_;
    std::deque<CloseBar> closes_, past_;
    CloseBar bar_{};
    double mean_ = 0;
    double stddev_ = 0;
    Tick reference_start_ = 0;
    Tick reference_end_ = 0;
};

class ZTrigger {
public:
    std::optional<Signal> process(const ZReference& reference, const Run& run, int minutes, Tick bar) {
        if (bar <= last_bar_) {
            return std::nullopt;
        }
        last_bar_ = bar;
        observed = reference.warm;
        auto before = previous_;
        const double before_roc = previous_roc_;
        previous_ = reference.value;
        previous_roc_ = reference.roc;
        if (!reference.value || !before) {
            return std::nullopt;
        }
        auto side = crossing(*before, *reference.value, z_threshold);
        if (side.empty() || !z_passes(side, *reference.value, reference.roc)) {
            return std::nullopt;
        }
        Signal signal;
        signal.minutes = minutes;
        signal.period = run.lookback_minutes / minutes;
        signal.threshold = run.threshold;
        signal.strategy = zscore_strategy;
        signal.side = side;
        signal.bar_kst = bar;
        signal.close = reference.close();
        signal.before = before_roc;
        signal.roc = reference.roc;
        signal.zscore = reference.context();
        signal.zscore["Previous"] = *before;
        return signal;
    }

    void invalidate() { previous_.reset(); }
    bool observed = false;

private:
    std::optional<double> previous_;
    double previous_roc_ = 0;
    Tick last_bar_ = 0;
};

class EmaTrend {
public:
    void add(CloseBar bar) {
        constexpr int period = 20;
        if (!valid_price(bar.close)) {
            throw std::runtime_error("invalid EMA close");
        }
        last_bar_ = bar;
        ++count_;
        if (count_ <= period) {
            sum_ += bar.close;
            if (count_ == period) {
                value_ = sum_ / period;
            }
        } else {
            previous_ = value_;
            value_ += (2.0 / (period + 1)) * (bar.close - value_);
        }
    }

    bool ready() const { return count_ > 20; }

    json check(std::string_view side) const {
        const bool passed = side == buy ? last_bar_.close > value_ && value_ > previous_
                                        : last_bar_.close < value_ && value_ < previous_;
        return {{"Close", last_bar_.close}, {"Value", value_}, {"Previous", previous_},
                {"BarKst", last_bar_.time}, {"Passed", passed},
                {"Reason", passed ? "EMA20 방향 일치" : "EMA20 가격 위치 또는 기울기 불일치(동일 값 포함)"}};
    }

private:
    CloseBar last_bar_{};
    int count_ = 0;
    double sum_ = 0, value_ = 0, previous_ = 0;
};

std::optional<double> recent_vol(const std::deque<CloseBar>& closes) {
    if (closes.size() < vol_window + 1) {
        return std::nullopt;
    }
    std::vector<double> returns;
    for (std::size_t i = closes.size() - vol_window; i < closes.size(); ++i) {
        returns.push_back((closes[i].close / closes[i - 1].close - 1) * 100);
    }
    const double mean = std::accumulate(returns.begin(), returns.end(), 0.0) / vol_window;
    return sample_stddev(returns, mean);
}

void add_candidates(std::vector<Signal>& signals, Signal signal, const EmaTrend& trend,
                    const ZReference& reference, std::optional<double> vol) {
    signal.vol = vol;
    json ema = trend.check(signal.side);
    json selection = reference.select(signal.side, ema.at("Passed").get<bool>());
    signal.ema = ema;
    signal.selection = selection;
    signals.push_back(signal);  // Raw momentum event is retained even when its filters reject it.

    signal.selection = nullptr;
    if (ema.at("Passed").get<bool>()) {
        signal.strategy = ema_strategy;
        if (signal.minutes == 5) {
            const bool capped = std::isfinite(signal.roc) && std::abs(signal.roc) < roc_limit - 1e-12;
            signal.roc_cap = {{"RocPct", signal.roc}, {"Limit", roc_limit}, {"Passed", capped},
                              {"Reason", capped ? "ROC 상한 통과: |ROC|<0.20%" :
                                                  "ROC 상한 제외: |ROC|≥0.20% 또는 유효하지 않은 값"}};
        }
        signals.push_back(signal);
    }
    if (selection.at("Passed").get<bool>()) {
        Signal selected = signal;
        selected.strategy = selection_strategy;
        selected.selection = selection;
        selected.roc_cap = nullptr;
        signals.push_back(std::move(selected));
    }

    if (signal.roc_cap.is_null() || !signal.roc_cap.at("Passed").get<bool>()) {
        return;
    }
    // All variants share the same entry. A rejected event never queues a later entry.
    const bool vol_valid = vol && std::isfinite(*vol) && *vol >= 0;
    const bool vol_passed = vol_valid && *vol >= vol_floor;
    const char* reason = "변동성 제외: 완료 1분 수익률 20개 부족 또는 유효하지 않은 값";
    if (vol_valid) {
        reason = vol_passed ? "변동성 통과: 표본 표준편차≥0.10%" : "변동성 제외: 표본 표준편차<0.10%";
    }
    json floor = {{"Metric", "sample-stdev-1m-close-returns-pct-v1"}, {"Window", vol_window},
                  {"Limit", vol_floor}, {"ValuePct", vol_valid ? json(*vol) : json{}},
                  {"Passed", vol_passed}, {"Reason", reason}};
    signal.strategy = roc_cap_strategy;
    signal.volatility_floor = floor;
    signals.push_back(signal);
    signal.strategy = ten_minute_strategy;
    signal.volatility_floor = nullptr;
    signals.push_back(signal);
    if (vol_passed) {
        signal.strategy = vol_floor_strategy;
        signal.volatility_floor = std::move(floor);
        signals.push_back(std::move(signal));
    }
}

void close_segment(Run& run, Tick end) {
    if (!run.segments.empty() && run.segments.back().end == 0) {
        run.segments.back().end = end;
    }
}

}  // namespace

struct DualMomentum::State {
    explicit State(const Run& run) : one(1, run), five(5, run), reference(run.lookback_minutes) {}

    void reset(const Run& run) {
        one = MomentumSeries(1, run);
        five = MomentumSeries(5, run);
        reference = ZReference(run.lookback_minutes);
        trend = EmaTrend();
        z_one = ZTrigger();
        z_five = ZTrigger();
        one_bars.clear();
        five_bars.clear();
        ready = false;
    }

    MomentumSeries one, five;
    ZReference reference;
    EmaTrend trend;
    ZTrigger z_one, z_five;
    std::deque<CloseBar> one_bars, five_bars;
    Tick bucket = 0, last_exchange = 0, last_received = 0;
    double last_price = 0;
    bool have_tick = false, skip_first = true, ready = false;
};

DualMomentum::DualMomentum(Run& run) : run_(run) {
    if (run.lookback_minutes < 5 || run.lookback_minutes > 100 || run.lookback_minutes % 5 != 0 ||
        !std::isfinite(run.threshold) || run.threshold < 0 || run.threshold > 100) {
        throw std::invalid_argument("invalid momentum lookback or threshold");
    }
    if (run.zwindow != z_window || run.zthreshold != z_threshold || run.zstd_floor != z_std_floor) {
        throw std::invalid_argument("unsupported Z-score configuration");
    }
    if (run.code.empty() || run.started_utc <= 0) {
        throw std::invalid_argument("missing futures code or invalid replay start");
    }
    state_ = std::make_unique<State>(run);
}

DualMomentum::~DualMomentum() = default;

std::vector<Signal> DualMomentum::tick(double price, Tick exchange, Tick received) {
    std::vector<Signal> signals;
    auto& s = *state_;
    if (run_.ended_utc != 0 || !valid_price(price) || exchange > received || received - exchange > 5 * second ||
        (s.have_tick && (exchange < s.last_exchange || received < s.last_received))) {
        return signals;
    }
    const Tick next = exchange / minute * minute;
    run_.last_tick_utc = received;
    if (s.have_tick && next > s.bucket) {
        const CloseBar closed{s.bucket + kst_offset, s.last_price};
        if (next - s.bucket != minute) {
            close_segment(run_, s.last_received);
            ++run_.gaps;
            run_.state = "공백 후 준비 중";
            s.reset(run_);
        } else if (!s.skip_first) {
            s.one_bars.push_back(closed);
            if (s.one_bars.size() > 500) {
                s.one_bars.pop_front();
            }
            s.trend.add(closed);
            s.reference.add(closed);
            auto z_first = s.z_one.process(s.reference, run_, 1, closed.time);
            if (!s.reference.value) {
                s.z_five.invalidate();
            }
            std::optional<Signal> z_second;
            if (closed.time / minute % 5 == 4) {
                z_second = s.z_five.process(s.reference, run_, 5, closed.time - 4 * minute);
                if (s.one_bars.size() >= 5 && s.one_bars[s.one_bars.size() - 5].time == closed.time - 4 * minute) {
                    s.five_bars.push_back({closed.time - 4 * minute, closed.close});
                    if (s.five_bars.size() > 120) {
                        s.five_bars.pop_front();
                    }
                }
            }
            auto one = s.one.process(s.one_bars, received + kst_offset);
            auto five = s.five.process(s.five_bars, received + kst_offset);
            const bool both_ready = s.reference.warm && s.z_one.observed && s.z_five.observed &&
                                    s.trend.ready() && s.one.ready() && s.five.ready();
            if (both_ready && !s.ready) {
                s.ready = true;
                run_.state = "동시 기록 중";
                run_.segments.push_back({received, 0});
            } else if (both_ready) {
                auto vol = recent_vol(s.one_bars);
                if (one) {
                    add_candidates(signals, std::move(*one), s.trend, s.reference, vol);
                }
                if (five) {
                    add_candidates(signals, std::move(*five), s.trend, s.reference, vol);
                }
                if (z_first) {
                    z_first->vol = vol;
                    signals.push_back(std::move(*z_first));
                }
                if (z_second) {
                    z_second->vol = vol;
                    signals.push_back(std::move(*z_second));
                }
            } else if (s.ready) {
                close_segment(run_, s.last_received);
                s.ready = false;
                run_.state = "양쪽 준비 대기";
            }
        }
        s.skip_first = false;
    }
    s.have_tick = true;
    s.bucket = next;
    s.last_exchange = exchange;
    s.last_received = received;
    s.last_price = price;
    return signals;
}

void DualMomentum::stop(Tick at) {
    if (run_.ended_utc == 0) {
        close_segment(run_, run_.last_tick_utc);
        run_.ended_utc = at;
        run_.state = "중지";
        run_.reason = "Offline replay ended";
    }
}

}  // namespace futures
