# Korean Index Futures Replay Engine

A C++20 command-line project that replays one-minute futures bars and writes
a structured JSON journal. It separates closed-bar momentum signals from the
logic that records entry prices, evaluation horizons, and outcomes.

This portfolio demo uses a synthetic timeline. See the
[timing contract](replay-timing.md) for how the replayer handles bar labels,
next-open entry proxies, due-time exits, and missing minutes. The
[worked timing fixture](tests/timing_oracle.md) shows how expected fills and
gross price movements are calculated.

| File | What to look for |
| --- | --- |
| [Replay CLI](src/futures_replay.cpp) | CSV validation, KST timestamps, and replay ordering |
| [Momentum engine](src/momentum_engine.cpp) | Indicator updates when a bar closes |
| [Outcome engine](src/hit_engine.cpp) | Entry prices, horizon marks, and gap handling |
| [CLI timing oracle](tests/timing_oracle.cmake) | Hand-calculated outcomes and timing checks |
| [Invalid input tests](tests/replay_bad_input.cmake) | Duplicate times, malformed rows, and invalid prices |

## Build and test

Use a C++20 compiler and CMake 3.24 or newer. CMake downloads the pinned
nlohmann/json source if a compatible version is unavailable locally.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

On Windows, use a Visual Studio build with the Desktop development with C++
workload. With a multi-configuration generator, the executable is under
`build/bin/Release`.

## Run the demo

```sh
mkdir -p demo/input demo/output
./build/bin/futures_replay --write-fixture > demo/input/synthetic-1m.csv
./build/bin/futures_replay demo/input demo/output sample-run.json
```

The generated sample contains 350 one-minute bars. The command reports its
signal counts and writes `demo/output/replay.json`. Entry and exit prices
are modeled from bar opens. The journal reports gross price movement before
fees and slippage. Historical market data and broker connectivity are outside
this demo.

With a Visual Studio Release build in PowerShell, run the equivalent commands
from the repository root.

```powershell
New-Item -ItemType Directory -Force -Path demo/input, demo/output | Out-Null
$replay = ".\build\bin\Release\futures_replay.exe"
& $replay --write-fixture | Set-Content -Encoding ascii demo/input/synthetic-1m.csv
& $replay demo/input demo/output sample-run.json
```
