#pragma once

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace futures {

using json = nlohmann::json;
using Tick = std::int64_t;
// Use the original replay's .NET tick scale in memory and on disk.
inline constexpr Tick second = 10'000'000;
inline constexpr Tick minute = 60 * second;
inline constexpr Tick day = 24 * 60 * minute;
inline constexpr Tick kst_offset = 9 * 60 * minute;
inline constexpr Tick unix_epoch = 621'355'968'000'000'000;
inline constexpr Tick last_datetime = 3'155'378'975'999'999'999;

inline constexpr std::string_view ema_strategy = "ema20-v1";
inline constexpr std::string_view zscore_strategy = "roc-z20-v1";
inline constexpr std::string_view selection_strategy = "momentum-ema-z1-v1";
inline constexpr std::string_view roc_cap_strategy = "ema20-roc-cap020-v1";
inline constexpr std::string_view ten_minute_strategy = "ema20-roc-cap020-h10-v1";
inline constexpr std::string_view vol_floor_strategy = "ema20-roc-cap020-vol010-v1";
inline constexpr std::string_view buy = "매수";
inline constexpr std::string_view sell = "매도";

inline constexpr int z_window = 20;
inline constexpr double z_threshold = 1.0;
inline constexpr double z_std_floor = 0.001;
inline constexpr double roc_limit = 0.20;
inline constexpr int vol_window = 20;
inline constexpr double vol_floor = 0.10;

inline int evaluation_minutes(std::string_view strategy) { return strategy == ten_minute_strategy ? 10 : 5; }
inline bool is_capped(std::string_view strategy) {
    return strategy == roc_cap_strategy || strategy == ten_minute_strategy || strategy == vol_floor_strategy;
}
inline bool valid_price(double price) { return std::isfinite(price) && price > 0; }

struct Signal {
    int minutes = 0;
    int period = 0;
    double threshold = 0;
    std::string side;
    std::string strategy;
    Tick bar_kst = 0;
    double close = 0;
    double before = 0;
    double roc = 0;
    std::optional<double> vol;
    json ema, zscore, selection, roc_cap, volatility_floor;
};

struct Segment {
    Tick start = 0;
    Tick end = 0;
};

struct Run {
    std::string id = "00000000000000000000000000000001";
    std::string server = "offline-bar-proxy";
    std::string code;
    std::optional<std::string> name;
    std::string state = "준비 중";
    std::string reason;
    int lookback_minutes = 5;
    int gaps = 0;
    double threshold = 0.05;
    int zwindow = z_window;
    double zthreshold = z_threshold;
    double zstd_floor = z_std_floor;
    Tick started_utc = 0;
    Tick ended_utc = 0;
    Tick last_tick_utc = 0;
    std::vector<Segment> segments;
};

}  // namespace futures
