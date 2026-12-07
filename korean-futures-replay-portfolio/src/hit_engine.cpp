#include "hit_engine.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <random>
#include <stdexcept>
#include <utility>

namespace futures {
namespace {

constexpr Tick grace = 30 * second;
constexpr Tick freshness = 5 * second;
constexpr std::string_view pending = "대기";
constexpr std::string_view unavailable = "평가 불가";
constexpr std::string_view historical = "historical-unverified";

std::string make_id() {
    thread_local std::mt19937_64 engine(std::random_device{}());
    constexpr std::string_view hex = "0123456789abcdef";
    std::string result;
    for (const std::uint64_t word : {engine(), engine()}) {
        for (int shift = 60; shift >= 0; shift -= 4) {
            result += hex[(word >> shift) & 15];
        }
    }
    result[12] = '4';
    result[16] = hex[8 + (engine() & 3)];
    return result;
}

std::string market_key(std::string_view server, std::string_view code) {
    return std::string(server) + "|" + std::string(code);
}

// The Framework's round-trip formatter tries 15 significant digits before 17.
std::string round_trip(double value) {
    if (value == 0) {
        return "0";
    }
    std::array<char, 64> buffer{};
    auto format = [&](int precision) {
        return std::to_chars(buffer.data(), buffer.data() + buffer.size(), value,
                             std::chars_format::general, precision).ptr;
    };
    auto end = format(15);
    double parsed = 0;
    const auto result = std::from_chars(buffer.data(), end, parsed);
    if (result.ec != std::errc{} || parsed != value) {
        end = format(17);
    }
    std::replace(buffer.data(), end, 'e', 'E');
    return std::string(buffer.data(), end);
}

std::string settings_threshold(double value) {
    std::array<char, 32> buffer{};
    const double rounded = std::round(value * 1000) / 1000;
    auto end = std::to_chars(buffer.data(), buffer.data() + buffer.size(),
                             rounded == 0 ? 0 : rounded, std::chars_format::fixed, 3).ptr;
    while (end > buffer.data() && end[-1] == '0') {
        --end;
    }
    if (end > buffer.data() && end[-1] == '.') {
        --end;
    }
    return std::string(buffer.data(), end);
}

std::string_view strategy_label(std::string_view strategy) {
    if (strategy == vol_floor_strategy) return "EMA + ROC<0.20% + 변동성≥0.10%";
    if (strategy == ten_minute_strategy) return "EMA + ROC<0.20% · 10분 평가";
    if (strategy == roc_cap_strategy) return "EMA + ROC<0.20%";
    if (strategy == selection_strategy) return "선별 모멘텀";
    if (strategy == zscore_strategy) return "Z-score 모멘텀";
    if (strategy == ema_strategy) return "모멘텀 + EMA20";
    return "기존 모멘텀";
}

std::string settings(const Signal& signal) {
    std::string value = std::to_string(signal.minutes) + "분봉 ROC(" +
                        std::to_string(signal.period) + ") ";
    value += signal.strategy == zscore_strategy ? "Z ±1 · 과거 20개 · 매분 기준"
                                               : "±" + settings_threshold(signal.threshold) + "%";
    if (is_capped(signal.strategy)) value += " · EMA20 · |ROC|<0.20%";
    if (signal.strategy == vol_floor_strategy) {
        value += " · 직전 완료 1분 수익률 20개 표본 표준편차≥0.10% · 5분 뒤 평가";
    }
    if (evaluation_minutes(signal.strategy) == 10) value += " · 10분 뒤 평가";
    return value;
}

bool passed(const json& evidence) {
    return !evidence.is_null() && evidence.at("Passed").get<bool>();
}

void validate_signal(const Signal& signal) {
    if ((signal.minutes != 1 && signal.minutes != 5 && signal.minutes != 15) ||
        signal.period < 1 || signal.period > 100 || !std::isfinite(signal.threshold) ||
        signal.threshold < 0 || signal.threshold > 100) {
        throw std::invalid_argument("Invalid ROC settings");
    }
    const auto& strategy = signal.strategy;
    if (!strategy.empty() && strategy != ema_strategy && strategy != zscore_strategy &&
        strategy != selection_strategy && !is_capped(strategy)) {
        throw std::invalid_argument("Unsupported signal strategy");
    }
    if (signal.side != "매수" && signal.side != "매도") {
        throw std::invalid_argument("Invalid signal side");
    }
    if (!signal.roc_cap.is_null() && (signal.minutes != 5 || !passed(signal.ema) ||
                                     signal.roc_cap.at("RocPct") != signal.roc)) {
        throw std::invalid_argument("Invalid five-minute ROC cap evidence");
    }
    if ((is_capped(strategy) && !passed(signal.roc_cap)) ||
        (!signal.volatility_floor.is_null() && strategy != roc_cap_strategy && strategy != vol_floor_strategy) ||
        (strategy == vol_floor_strategy && !passed(signal.volatility_floor)) ||
        (strategy == ema_strategy && !passed(signal.ema)) ||
        (strategy == selection_strategy && !passed(signal.selection)) ||
        (strategy == zscore_strategy && signal.zscore.is_null())) {
        throw std::invalid_argument("Signal strategy lacks its required evidence");
    }
}

template <typename T>
json nullable(const std::optional<T>& value) {
    return value ? json(*value) : json(nullptr);
}

}  // namespace

double HitEngine::Record::points(Quote quote) const {
    return (signal.side == "매수" ? 1 : -1) * (quote.price - entry->price);
}

json HitEngine::Record::serialize() const {
    const bool has_vol = signal.vol && std::isfinite(*signal.vol) && *signal.vol >= 0;
    const bool has_roc = has_vol || !signal.roc_cap.is_null();
    auto price = [](const std::optional<Quote>& quote) {
        return quote ? json(quote->price) : json(nullptr);
    };
    auto time = [](const std::optional<Quote>& quote) { return quote ? quote->at : Tick{0}; };
    auto trade_class = [](const std::optional<Quote>& quote) {
        return quote ? json(historical) : json(nullptr);
    };
    auto movement = [&](const std::optional<Quote>& quote) {
        return quote && entry ? json(points(*quote)) : json(nullptr);
    };
    return {
        {"Schema", 1}, {"Minutes", signal.minutes}, {"Period", signal.period}, {"SamplePolicy", 2},
        {"SampleReason", sample_reason}, {"OverlapRecordId", overlap_record_id},
        {"PolicyLabel", "실제 완료 기준"}, {"Id", id}, {"Server", server}, {"Code", code},
        {"Name", nullable(name)}, {"Side", signal.side}, {"State", state}, {"Reason", reason},
        {"ExperimentId", experiment_id}, {"Strategy", signal.strategy}, {"Ema", signal.ema},
        {"ZScore", signal.zscore}, {"Selection", signal.selection}, {"RocCap", signal.roc_cap},
        {"VolatilityFloor", signal.volatility_floor}, {"EvaluationMinutes", evaluation_minutes(signal.strategy)},
        {"StrategyLabel", strategy_label(signal.strategy)}, {"Threshold", signal.threshold},
        {"SignalUtc", at}, {"DueUtc", due}, {"BarKst", signal.bar_kst},
        {"EntryExchangeUtc", time(entry)}, {"EntryReceivedUtc", time(entry)}, {"EntryPrice", price(entry)},
        {"ExitExchangeUtc", time(exit)}, {"ExitReceivedUtc", time(exit)}, {"ExitPrice", price(exit)},
        {"DirectionPoints", movement(exit)}, {"EntryTradeClass", trade_class(entry)},
        {"ExitTradeClass", trade_class(exit)}, {"Price1mTradeClass", trade_class(one_minute)},
        {"Price15mTradeClass", trade_class(fifteen_minutes)}, {"Price1m", price(one_minute)},
        {"Price15m", price(fifteen_minutes)}, {"Price1mExchangeUtc", time(one_minute)},
        {"Price15mExchangeUtc", time(fifteen_minutes)},
        {"RocPct", has_roc ? json(signal.roc) : json(nullptr)},
        {"VolPct", has_vol ? nullable(signal.vol) : json(nullptr)},
        {"RocZ", has_vol && *signal.vol > 0
                     ? json(signal.roc / (*signal.vol * std::sqrt(signal.minutes * signal.period)))
                     : json(nullptr)},
        {"Points1m", movement(one_minute)}, {"Points15m", movement(fifteen_minutes)},
        {"SampleEligible", sample_eligible}, {"SoundEnabled", false}, {"Cohort", cohort},
        {"Completed", exit.has_value()}, {"Settings", settings(signal)},
    };
}

void HitEngine::observe(const Run& run, double price, Tick at) {
    expire(at);
    if (!valid_price(price)) {
        return;
    }
    const auto key = market_key(run.server, run.code);
    const auto previous = quotes_.find(key);
    if (previous != quotes_.end() && at < previous->second.at) {
        return;
    }
    const Quote quote{price, at};
    quotes_.insert_or_assign(key, quote);
    for (auto& record : records_) {
        if (record.server != run.server || record.code != run.code || !record.entry) continue;
        if (record.state == pending && at >= record.due) {
            record.exit = quote;
            const auto movement = record.points(quote);
            record.state = movement > 0 ? "적중" : movement < 0 ? "실패" : "보합";
            record.reason = "목표 시각 이후 첫 유효 체결";
        }
        if (record.horizons_closed) continue;
        const Tick short_due = record.at + minute;
        if (!record.one_minute && at >= short_due && at <= short_due + grace) {
            record.one_minute = quote;
        }
        const Tick long_due = record.at + 15 * minute;
        if (!record.fifteen_minutes && at >= long_due && at <= long_due + grace) {
            record.fifteen_minutes = quote;
        }
        record.horizons_closed = at > long_due + grace;
    }
}

void HitEngine::register_signal(const Run& run, const Signal& signal, Tick at) {
    validate_signal(signal);
    expire(at);
    const auto market = market_key(run.server, run.code);
    std::string cohort = market + "|" + std::to_string(signal.minutes) + "|" +
                         std::to_string(signal.period) + "|" + round_trip(signal.threshold);
    if (!run.id.empty()) cohort += "|회차:" + run.id;
    cohort += "|표본기준:2";
    if (!signal.strategy.empty()) cohort += "|전략:" + signal.strategy;
    const auto identity = cohort + "|" + std::to_string(signal.bar_kst) + "|" + signal.side;
    if (identities_.contains(identity)) {
        return;
    }

    Record record;
    record.signal = signal;
    record.id = make_id();
    record.server = run.server;
    record.code = run.code;
    record.name = run.name;
    record.experiment_id = run.id;
    record.cohort = std::move(cohort);
    record.at = at;
    record.due = at + evaluation_minutes(signal.strategy) * minute;

    const auto quote = quotes_.find(market);
    if (quote == quotes_.end() || at < quote->second.at || at - quote->second.at > freshness) {
        record.state = unavailable;
        record.reason = "발생 시점의 5초 이내 실시간 가격 없음";
    } else {
        record.entry = quote->second;
        record.sample_eligible = true;
        record.sample_reason = "이전 대표 신호의 실제 평가 구간과 겹치지 않음";
        for (const auto& previous : records_) {
            if (previous.cohort != record.cohort || !previous.sample_eligible || at < previous.at) continue;
            const bool blocked_by_pending = previous.state == pending;
            if (blocked_by_pending || (previous.exit && at < previous.exit->at)) {
                record.sample_eligible = false;
                record.overlap_record_id = previous.id;
                record.sample_reason = blocked_by_pending ? "발생 당시 이전 대표 신호가 평가 대기 중"
                                                          : "이전 대표 신호의 실제 평가 완료 전 발생";
                break;
            }
        }
    }
    identities_.insert(identity);
    records_.push_back(std::move(record));
}

void HitEngine::expire(Tick at) {
    for (auto& record : records_) {
        if (record.state == pending && at > record.due + grace) {
            record.state = unavailable;
            record.reason = std::to_string(evaluation_minutes(record.signal.strategy)) +
                            "분 경과 후 30초 내 유효 체결 없음";
        }
    }
}

void HitEngine::interrupt(std::string_view reason) {
    quotes_.clear();
    for (auto& record : records_) {
        record.horizons_closed = true;
        if (record.state == pending) {
            record.state = unavailable;
            record.reason = reason;
        }
    }
}

std::vector<json> HitEngine::release_records() {
    std::vector<json> output;
    output.reserve(records_.size());
    for (const auto& record : records_) {
        output.push_back(record.serialize());
    }
    records_.clear();
    identities_.clear();
    quotes_.clear();
    return output;
}

}  // namespace futures
