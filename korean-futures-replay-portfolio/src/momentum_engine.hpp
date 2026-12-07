#pragma once

#include "futures_common.hpp"

#include <memory>

namespace futures {

class DualMomentum {
public:
    explicit DualMomentum(Run& run);
    ~DualMomentum();
    std::vector<Signal> tick(double price, Tick exchange, Tick received);
    void stop(Tick at);

private:
    struct State;
    Run& run_;
    std::unique_ptr<State> state_;
};

}  // namespace futures
