#include "futures_common.hpp"
#include "hit_engine.hpp"
#include "momentum_engine.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <locale>
#include <map>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace futures {
namespace {

namespace fs = std::filesystem;
namespace ch = std::chrono;

struct Bar {
    Tick label;
    double open, close;
};
struct Gap {
    Tick previous, next;
};
struct Result {
    Run run;
    std::vector<json> records;
    std::vector<Gap> gaps;
    std::size_t source_bars = 0, used_bars = 0, excluded_auction_bars = 0;
};

class Checks {
public:
    void require(bool valid, std::string_view message) {
        ++count;
        if (!valid) {
            throw std::runtime_error(std::string(message));
        }
    }
    std::size_t count = 0;
};

std::string ascii_lowercase(std::string_view value) {
    std::string result(value);
    for (char& c : result) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return result;
}

const json* lookup(const json& object, std::string_view name) {
    const auto exact = object.find(name);
    if (exact != object.end()) {
        return &*exact;
    }
    const auto lowercase_name = ascii_lowercase(name);
    for (auto [key, value] : object.items()) {
        if (ascii_lowercase(key) == lowercase_name) {
            return &value;
        }
    }
    return nullptr;
}

template<class T>
void read_key(const json& document, std::string_view key, T& target) {
    if (const json* value = lookup(document, key); value && !value->is_null()) {
        target = value->get<T>();
    }
}

Run load_run(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("could not read replay configuration: " + path.string());
    }
    // Accept the BOM that a Windows editor may put in the original JSON configuration.
    json document = json::parse(input, nullptr, true, false);
    if (!document.is_object()) {
        throw std::invalid_argument("replay configuration must be a JSON object");
    }
    Run run;
    read_key(document, "LookbackMinutes", run.lookback_minutes);
    read_key(document, "Threshold", run.threshold);
    read_key(document, "ZWindow", run.zwindow);
    read_key(document, "ZThreshold", run.zthreshold);
    read_key(document, "ZStdFloor", run.zstd_floor);
    read_key(document, "Code", run.code);
    if (auto name = lookup(document, "Name"); name && !name->is_null()) {
        run.name = name->get<std::string>();
    }
    return run;
}

int digits(std::string_view text) {
    int value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') {
            throw std::invalid_argument("invalid KST timestamp");
        }
        value = value * 10 + c - '0';
    }
    return value;
}

Tick parse_kst(std::string_view text) {
    if (text.size() != 19 || text[4] != '-' || text[7] != '-' || text[10] != ' ' ||
        text[13] != ':' || text[16] != ':') {
        throw std::invalid_argument("expected KST timestamp yyyy-MM-dd HH:mm:ss");
    }
    const ch::year_month_day ymd(ch::year{digits(text.substr(0, 4))},
                                ch::month{static_cast<unsigned>(digits(text.substr(5, 2)))},
                                ch::day{static_cast<unsigned>(digits(text.substr(8, 2)))});
    const int h = digits(text.substr(11, 2));
    const int m = digits(text.substr(14, 2));
    const int s = digits(text.substr(17, 2));
    if (!ymd.ok() || int(ymd.year()) == 0 || h >= 24 || m >= 60 || s >= 60) {
        throw std::invalid_argument("invalid KST date or time");
    }
    if (s != 0) {
        throw std::invalid_argument("expected minute-aligned KST timestamp");
    }
    return unix_epoch + ch::sys_days{ymd}.time_since_epoch().count() * day + h * 60 * minute +
           m * minute;
}

std::string display_kst(Tick value) {
    const ch::sys_seconds stamp{ch::seconds{(value - unix_epoch) / second}};
    const auto midnight = ch::floor<ch::days>(stamp);
    const ch::year_month_day date{midnight};
    const ch::hh_mm_ss elapsed{stamp - midnight};
    std::ostringstream formatted;
    formatted.imbue(std::locale::classic());
    formatted << std::setfill('0') << std::setw(4) << int(date.year()) << '-' << std::setw(2)
              << unsigned(date.month()) << '-' << std::setw(2) << unsigned(date.day()) << ' '
              << std::setw(2) << elapsed.hours().count() << ':' << std::setw(2) << elapsed.minutes().count()
              << ':' << std::setw(2) << elapsed.seconds().count();
    return formatted.str();
}

std::string_view trim(std::string_view value) {
    const auto begin = value.find_first_not_of(" \r\t");
    if (begin == std::string_view::npos) {
        return {};
    }
    return value.substr(begin, value.find_last_not_of(" \r\t") - begin + 1);
}

double parse_price(std::string_view value) {
    constexpr auto invalid = "open and close must be finite and positive";
    value = trim(value);
    if (value.starts_with('+')) {
        value.remove_prefix(1);
    }
    if (value.empty()) {
        throw std::invalid_argument(invalid);
    }
    double price = 0;
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), price);
    if (error != std::errc{} || end != value.data() + value.size() || !valid_price(price)) {
        throw std::invalid_argument(invalid);
    }
    return price;
}

bool csv_filename(const fs::path& path) {
    // The original glob is case-insensitive on Windows.
    return ascii_lowercase(path.filename().string()).ends_with("-1m.csv");
}

std::vector<Bar> load_bars(const fs::path& directory, Checks& checks) {
    std::vector<Bar> bars;
    for (const auto& entry : fs::directory_iterator(directory)) {
        if (!entry.is_regular_file() || !csv_filename(entry.path())) {
            continue;
        }
        std::ifstream input(entry.path(), std::ios::binary);
        std::string line;
        if (!std::getline(input, line)) {
            throw std::runtime_error("could not read CSV header: " + entry.path().string());
        }
        std::string_view header(line);
        if (header.starts_with("\xef\xbb\xbf")) {
            header.remove_prefix(3);
        }
        if (header.ends_with('\r')) {
            header.remove_suffix(1);
        }
        if (header != "TimeKst,Open,High,Low,Close,Volume" &&
            !header.starts_with("TimeKst,Open,High,Low,Close,Volume,")) {
            throw std::runtime_error("unexpected CSV schema: " + entry.path().string());
        }
        std::size_t number = 1;
        while (std::getline(input, line)) {
            ++number;
            if (trim(line).empty()) {
                continue;
            }
            try {
                std::string_view fields[6];
                std::string_view remaining(line);
                for (std::size_t i = 0; i < std::size(fields); ++i) {
                    const auto comma = remaining.find(',');
                    if (comma == std::string_view::npos && i + 1 < std::size(fields)) {
                        throw std::invalid_argument("missing CSV fields");
                    }
                    fields[i] = remaining.substr(0, comma);
                    if (fields[i].find('"') != std::string_view::npos) {
                        throw std::invalid_argument("quoted CSV fields are not supported in the replay columns");
                    }
                    if (comma != std::string_view::npos) {
                        remaining.remove_prefix(comma + 1);
                    }
                }
                bars.push_back({parse_kst(fields[0]), parse_price(fields[1]), parse_price(fields[4])});
            } catch (const std::invalid_argument& error) {
                throw std::runtime_error(entry.path().string() + ':' + std::to_string(number) +
                                         ": " + error.what());
            }
        }
        if (input.bad()) {
            throw std::runtime_error("could not read CSV: " + entry.path().string());
        }
    }
    if (bars.empty()) {
        throw std::runtime_error("no minute bars found in *-1m.csv files");
    }
    std::ranges::sort(bars, {}, &Bar::label);
    for (std::size_t i = 1; i < bars.size(); ++i) {
        checks.require(bars[i].label > bars[i - 1].label, "duplicate minute timestamp");
    }
    return bars;
}

void flush(Result& result, HitEngine& hits, std::string_view reason) {
    hits.interrupt(reason);
    auto records = hits.release_records();
    result.records.insert(result.records.end(), std::make_move_iterator(records.begin()),
                          std::make_move_iterator(records.end()));
}

Result replay(const std::vector<Bar>& bars, const Run& config, Checks& checks) {
    constexpr Tick first_regular_end = (8 * 60 + 46) * minute;
    constexpr Tick last_regular_end = (15 * 60 + 35) * minute;
    constexpr Tick close_proxy_offset = 59 * second;
    Result result;
    result.run = config;
    result.run.started_utc = bars.front().label / day * day - kst_offset;
    result.source_bars = bars.size();

    DualMomentum strategy(result.run);
    HitEngine hits;
    Tick previous = 0;
    for (const auto& bar : bars) {
        const Tick time_of_day = bar.label % day;
        if (time_of_day < first_regular_end || time_of_day > last_regular_end) {
            ++result.excluded_auction_bars;
            continue;
        }
        const Tick start = bar.label - minute - kst_offset;
        if (previous != 0 && start - previous != minute) {
            result.gaps.push_back({previous, start});
            flush(result, hits, "Historical gap/session boundary; no fill across gap");
            hits = HitEngine{};
        }
        // At the boundary, settle older outcomes and cache this open for fills.
        // The signal decision finalizes the preceding bucket before taking this tick's price.
        hits.observe(result.run, bar.open, start);
        for (const auto& signal : strategy.tick(bar.open, start, start)) {
            hits.register_signal(result.run, signal, start);
        }
        const Tick close = start + close_proxy_offset;
        checks.require(strategy.tick(bar.close, close, close).empty(), "unfinished bar produced a signal");
        previous = start;
        ++result.used_bars;
    }
    if (result.used_bars == 0) {
        throw std::runtime_error("no bars in the regular replay window");
    }
    flush(result, hits, "End of data; no future price");
    strategy.stop(previous + close_proxy_offset);
    return result;
}

std::string record_key(const json& record, std::string_view strategy) {
    return std::to_string(record.at("SignalUtc").get<Tick>()) + "|" +
           std::to_string(record.at("Minutes").get<int>()) + "|" + std::string(strategy) + "|" +
           record.at("Side").get<std::string>();
}

void check_same(const json& left, const json& right, std::initializer_list<const char*> fields,
                Checks& checks, std::string_view message) {
    checks.require(std::ranges::all_of(fields, [&](const char* field) {
        return left.at(field) == right.at(field);
    }), message);
}

void validate(const Result& result, Checks& checks) {
    std::map<std::string, const json*> records;
    for (const auto& record : result.records) {
        auto key = record_key(record, record.at("Strategy").get<std::string>());
        if (!records.emplace(std::move(key), &record).second) {
            throw std::runtime_error("duplicate replay event");
        }
    }
    std::map<std::string, Tick> last_end;
    std::size_t baselines = 0, tens = 0, passed = 0, candidates = 0;
    for (const auto& record : result.records) {
        auto strategy = record.at("Strategy").get<std::string>();
        const auto& floor = record.at("VolatilityFloor");
        const std::string baseline_key = record_key(record, roc_cap_strategy);
        if (strategy == roc_cap_strategy) {
            ++baselines;
            checks.require(!floor.is_null(), "baseline lacks volatility-floor evidence");
            const auto& vol = record.at("VolPct");
            const bool accepted = !vol.is_null() && vol.get<double>() >= vol_floor;
            checks.require(floor.at("Passed") == accepted, "volatility floor must include exactly 0.10%");
            checks.require(accepted == records.contains(record_key(record, vol_floor_strategy)),
                           "candidate must exactly match the baseline subset");
            passed += accepted;
        }
        if (strategy == ten_minute_strategy) {
            ++tens;
            checks.require(records.contains(baseline_key), "ten-minute event lacks baseline");
            check_same(record, *records.at(baseline_key), {"EntryPrice", "SignalUtc", "Side", "RocPct"},
                       checks, "ten-minute event changed the original entry");
        }
        if (strategy == vol_floor_strategy) {
            ++candidates;
            checks.require(records.contains(baseline_key), "volatility candidate lacks baseline");
            checks.require(record.at("Minutes") == 5 && record.at("EvaluationMinutes") == 5 &&
                               !floor.is_null() && floor.at("Passed") == true,
                           "volatility candidate is not a passed five-minute event");
            const auto& baseline = *records.at(baseline_key);
            check_same(record, baseline, {"EntryPrice", "EntryExchangeUtc", "EntryReceivedUtc",
                                          "SignalUtc", "DueUtc", "BarKst", "VolPct", "RocPct"},
                       checks, "volatility candidate changed the original entry");
            check_same(record, baseline, {"ExitPrice", "ExitExchangeUtc", "ExitReceivedUtc",
                                          "DirectionPoints", "State"},
                       checks, "volatility candidate changed the original outcome");
            checks.require(baseline.at("Cohort") != record.at("Cohort"), "candidate must use its own cohort");
        }
        checks.require(record.at("SoundEnabled") == false && record.at("EntryTradeClass") == "historical-unverified",
                       "offline replay must use unverified entry prices and no sound");
        const Tick at = record.at("SignalUtc").get<Tick>();
        const auto minutes = record.at("Minutes").get<int>();
        checks.require(at >= record.at("BarKst").get<Tick>() - kst_offset + minutes * minute,
                       "signal used an unfinished bar");
        if (record.at("Completed") == false) {
            continue;
        }
        const Tick exit = record.at("ExitReceivedUtc").get<Tick>();
        checks.require(exit == at + evaluation_minutes(strategy) * minute, "incorrect evaluation horizon");
        for (const auto& gap : result.gaps) {
            checks.require(!(at <= gap.previous && exit >= gap.next), "evaluation crossed a data gap");
        }
        if (record.at("SampleEligible") == true) {
            const auto cohort = record.at("Cohort").get<std::string>();
            auto& end = last_end[cohort];
            checks.require(at >= end, "representative outcome intervals overlap");
            end = exit;
        }
    }
    checks.require(baselines == tens, "original five- and ten-minute signal counts differ");
    checks.require(passed == candidates, "baseline and candidate counts differ");
}

std::vector<Bar> synthetic_bars() {
    const Tick begin = parse_kst("2026-01-05 08:46:00");
    std::vector<Bar> bars;
    for (int i = 0; i < 350; ++i) {
        // The five-minute-period wave raises minute volatility, while the slow
        // wave supplies five-minute crossings both above and below the floor.
        const double scale = i < 150 ? .2 : 4;
        const double pi = std::acos(-1.0);
        const double price = 1000 + scale * std::sin(i * 2 * pi / 5) + 2 * std::sin(i * .18);
        bars.push_back({begin + i * minute, price, price});
    }
    return bars;
}

json entry_evidence(const json& record) {
    return json::array({record_key(record, record.at("Strategy").get<std::string>()),
                        record.at("EntryPrice"), record.at("RocPct"), record.at("VolPct"),
                        record.at("VolatilityFloor")});
}

void run_synthetic_checks(const Run& config, Checks& checks) {
    auto bars = synthetic_bars();
    const auto full = replay(bars, config, checks);
    validate(full, checks);
    int baseline = 0, candidates = 0, rejected = 0;
    for (const auto& record : full.records) {
        if (record.at("Strategy") == roc_cap_strategy) {
            ++baseline;
            rejected += record.at("VolatilityFloor").at("Passed") == false;
        }
        candidates += record.at("Strategy") == vol_floor_strategy;
    }
    checks.require(baseline > 0 && candidates > 0 && rejected > 0,
                   "synthetic fixture must exercise both volatility decisions");

    const std::vector<Bar> prior_bars(bars.begin(), bars.begin() + 240);
    const auto prefix = replay(prior_bars, config, checks);
    const Tick cutoff = prior_bars.back().label - minute - kst_offset;
    std::vector<json> prefix_rows, full_rows;
    for (const auto& record : prefix.records) {
        prefix_rows.push_back(entry_evidence(record));
    }
    for (const auto& record : full.records) {
        if (record.at("SignalUtc").get<Tick>() <= cutoff) {
            full_rows.push_back(entry_evidence(record));
        }
    }
    checks.require(prefix_rows == full_rows, "future bars changed past entry evidence");

    const Tick begin = bars.front().label;
    bars.erase(bars.begin() + 200);
    const auto with_gap = replay(bars, config, checks);
    validate(with_gap, checks);
    for (const auto& record : with_gap.records) {
        const Tick kst = record.at("SignalUtc").get<Tick>() + kst_offset;
        checks.require(kst < begin + 200 * minute || kst >= begin + 220 * minute,
                       "pre-gap bars incorrectly reused for the shared warmup");
    }
}

json run_json(const Run& run) {
    json segments = json::array();
    for (const auto& segment : run.segments) {
        segments.push_back({{"StartUtc", segment.start}, {"EndUtc", segment.end}});
    }
    return {{"CollectorVersion", 3}, {"SamplePolicy", 2}, {"ComparisonVersion", 7},
            {"ZWindow", run.zwindow}, {"ZThreshold", run.zthreshold}, {"ZStdFloor", run.zstd_floor},
            {"CanResume", true}, {"CollectionLabel", "실제 체결만 수집 v3 · EMA ROC 상한 · 5분 변동성≥0.10% 비교 추가 · 실제 완료 기준"},
            {"Strategies", json::array({"", ema_strategy, zscore_strategy, selection_strategy,
                                         roc_cap_strategy, ten_minute_strategy, vol_floor_strategy})},
            {"Id", run.id}, {"Server", run.server}, {"Code", run.code},
            {"Name", run.name ? json(*run.name) : json{}}, {"State", run.state}, {"Reason", run.reason},
            {"LookbackMinutes", run.lookback_minutes}, {"Gaps", run.gaps}, {"Threshold", run.threshold},
            {"StartedUtc", run.started_utc}, {"EndedUtc", run.ended_utc}, {"LastTickUtc", run.last_tick_utc},
            {"Sound", false}, {"SoundStrategy", ""}, {"Segments", std::move(segments)}};
}

json gaps_json(const std::vector<Gap>& gaps) {
    json result = json::array();
    for (const auto& gap : gaps) {
        result.push_back({{"Previous", display_kst(gap.previous + kst_offset)},
                          {"Next", display_kst(gap.next + kst_offset)},
                          {"MissingMinutes", (gap.next - gap.previous) / minute - 1}});
    }
    return result;
}

void write_result(const fs::path& output_path, const Result& result, const Checks& checks) {
    const json gaps = gaps_json(result.gaps);
    const json run = run_json(result.run);
    const auto path = output_path / "replay.json";
    std::ofstream output(path, std::ios::binary);
    if (!output) {
        throw std::runtime_error("could not write replay.json: " + path.string());
    }
    // Serialize one record at a time so a long replay does not duplicate the
    // full journal in memory when forming the document.
    output << "{\"Records\":[";
    bool first = true;
    for (const auto& record : result.records) {
        if (!first) {
            output << ',';
        }
        output << record;
        first = false;
    }
    output << "],\"Gaps\":" << gaps << ",\"SourceBars\":" << result.source_bars
           << ",\"UsedBars\":" << result.used_bars << ",\"ExcludedAuctionBars\":" << result.excluded_auction_bars
           << ",\"Checks\":" << checks.count << ",\"Run\":" << run << '}';
    output.close();
    if (!output) {
        throw std::runtime_error("error writing replay.json");
    }
}

int cli(int argc, char* argv[]) {
    Checks checks;
    if (argc == 2 && std::string_view(argv[1]) == "--self-test") {
        Run config;
        config.code = "SYNTHETIC";
        config.name = "Synthetic futures";
        run_synthetic_checks(config, checks);
        std::cout << "Synthetic futures replay passed " << checks.count << " checks\n";
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--write-fixture") {
        std::cout << "TimeKst,Open,High,Low,Close,Volume,Fixture\n";
        std::cout << std::setprecision(17);
        for (const auto& bar : synthetic_bars()) {
            const auto price = bar.open;
            std::cout << display_kst(bar.label) << ',' << price << ',' << price << ',' << price << ','
                      << price << ",0,synthetic\n";
        }
        return 0;
    }
    if (argc != 4 || std::string_view(argv[1]) == "--help") {
        std::ostream& stream = argc == 2 && std::string_view(argv[1]) == "--help" ? std::cout : std::cerr;
        stream << "Usage: futures_replay INPUT_DIRECTORY OUTPUT_DIRECTORY CONFIG.json\n"
                  "       futures_replay --self-test\n"
                  "       futures_replay --write-fixture\n";
        return &stream == &std::cout ? 0 : 2;
    }
    const auto input = fs::canonical(argv[1]);
    const auto output = fs::canonical(argv[2]);
    if (!fs::is_directory(input) || !fs::is_directory(output)) {
        throw std::invalid_argument("input and output must be existing directories");
    }
    checks.require(!fs::equivalent(input, output), "input and output directories must differ");
    const auto config = load_run(argv[3]);
    run_synthetic_checks(config, checks);
    auto result = replay(load_bars(input, checks), config, checks);
    validate(result, checks);
    write_result(output, result, checks);
    std::size_t baseline = 0, candidate = 0;
    for (const auto& record : result.records) {
        baseline += record.at("Strategy") == roc_cap_strategy;
        candidate += record.at("Strategy") == vol_floor_strategy;
    }
    std::cout << result.used_bars << " bars; " << result.records.size() << " total strategy signals; "
              << baseline << " baseline-five; " << candidate << " volatility-floor-five; checks="
              << checks.count << '\n';
    return 0;
}

}  // namespace
}  // namespace futures

int main(int argc, char* argv[]) {
    try {
        return futures::cli(argc, argv);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
