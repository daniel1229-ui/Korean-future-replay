# Korean-future-replay

A C++20 portfolio project for replaying Korean index futures one-minute bars. It is organized as a deterministic offline replay engine that validates KST CSV input, applies closed-bar momentum indicators, and writes structured JSON journals.

> This repository is a synthetic and historical-input replay demo. It does not connect to a broker or use live market data.

## Project layout

- [`korean-futures-replay-portfolio/`](korean-futures-replay-portfolio/) — CMake project and executable
  - [`src/futures_replay.cpp`](korean-futures-replay-portfolio/src/futures_replay.cpp) — CLI, CSV parsing, replay orchestration, and JSON output
  - [`src/momentum_engine.cpp`](korean-futures-replay-portfolio/src/momentum_engine.cpp) — closed-bar momentum indicators
  - [`src/hit_engine.cpp`](korean-futures-replay-portfolio/src/hit_engine.cpp) — signal entries, evaluation horizons, and outcomes
  - [`tests/`](korean-futures-replay-portfolio/tests/) — CLI, timing, and invalid-input tests
  - [`replay-timing.md`](korean-futures-replay-portfolio/replay-timing.md) — replay timing and fill contract
  - [`sample-run.json`](korean-futures-replay-portfolio/sample-run.json) — example run configuration

## How the replay works

`futures_replay.cpp` connects two engines. `DualMomentum` generates
signals from completed bars. `HitEngine` records entries at the next
bar's open and evaluates outcomes at the five- and ten-minute horizons.

The timing test checks a hand-calculated buy entry at 1,010.
It expects a five-minute exit at 1,017 (+7 points) and a ten-minute
exit at 1,008 (−2 points). A separate case verifies that a missing
minute prevents an outcome from filling across the gap.

The demo uses synthetic data. Historical user data can be replayed when
it is converted into one contract's one-minute CSV bars with KST end
labels. Raw broker logs must first be converted into that format.
Open prices are simulated fill proxies, not actual executions.

CSV rows must use:

```text
TimeKst,Open,High,Low,Close,Volume
```

Additional columns are allowed. Open and Close must be finite positive prices.

## Build

Requirements:

- C++20 compiler
- CMake 3.24 or newer
- Internet access on the first build if nlohmann/json 3.12.0 is not already available locally

```sh
cd korean-futures-replay-portfolio
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

## Run the synthetic demo

```sh
cd korean-futures-replay-portfolio
mkdir -p demo/input demo/output
./build/bin/futures_replay --write-fixture > demo/input/synthetic-1m.csv
./build/bin/futures_replay demo/input demo/output sample-run.json
```

On Windows with a Visual Studio multi-configuration build:

```powershell
cd korean-futures-replay-portfolio
New-Item -ItemType Directory -Force -Path demo/input, demo/output | Out-Null
$replay = ".\build\bin\Release\futures_replay.exe"
& $replay --write-fixture | Set-Content -Encoding ascii demo/input/synthetic-1m.csv
& $replay demo/input demo/output sample-run.json
```

The fixture contains 350 synthetic one-minute bars and produces `demo/output/replay.json` with run metadata and strategy records.

## Documentation

- [Project README](korean-futures-replay-portfolio/README.md)
- [Replay timing contract](korean-futures-replay-portfolio/replay-timing.md)
- [Timing oracle explanation](korean-futures-replay-portfolio/tests/timing_oracle.md)
