#pragma once

#include "futures_common.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace futures {

// The offline replay receives a single, simultaneous exchange and receipt time
// per minute open. Records are retained until a session break or end of input.
class HitEngine {
public:
    void observe(const Run& run, double price, Tick at);
    void register_signal(const Run& run, const Signal& signal, Tick at);
    void interrupt(std::string_view reason);
    std::vector<json> release_records();

private:
    struct Quote {
        double price;
        Tick at;
    };

    struct Record {
        Signal signal;
        std::string id;
        std::string server;
        std::string code;
        std::optional<std::string> name;
        std::string experiment_id;
        std::string cohort;
        std::string state = "대기";
        std::string reason;
        std::string sample_reason;
        std::string overlap_record_id;
        Tick at;
        Tick due;
        std::optional<Quote> entry;
        std::optional<Quote> exit;
        std::optional<Quote> one_minute;
        std::optional<Quote> fifteen_minutes;
        bool sample_eligible = false;
        bool horizons_closed = false;

        double points(Quote quote) const;
        json serialize() const;
    };

    void expire(Tick at);

    std::vector<Record> records_;
    std::unordered_set<std::string> identities_;
    std::unordered_map<std::string, Quote> quotes_;
};

}  // namespace futures
