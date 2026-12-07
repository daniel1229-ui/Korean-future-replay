file(MAKE_DIRECTORY "${FIXTURE_ROOT}/input" "${FIXTURE_ROOT}/output")
execute_process(
    COMMAND "${REPLAY}" --write-fixture
    OUTPUT_FILE "${FIXTURE_ROOT}/input/synthetic-1m.csv"
    RESULT_VARIABLE fixture_exit
)
if(NOT fixture_exit EQUAL 0)
    message(FATAL_ERROR "Failed to write futures replay fixture")
endif()
execute_process(
    COMMAND "${REPLAY}" "${FIXTURE_ROOT}/input" "${FIXTURE_ROOT}/output" "${CONFIG}"
    RESULT_VARIABLE replay_exit
)
if(NOT replay_exit EQUAL 0)
    message(FATAL_ERROR "Futures replay failed with exit code ${replay_exit}")
endif()
file(READ "${FIXTURE_ROOT}/output/replay.json" replay_json)
string(JSON source_bars GET "${replay_json}" SourceBars)
string(JSON used_bars GET "${replay_json}" UsedBars)
string(JSON record_count LENGTH "${replay_json}" Records)
string(JSON code GET "${replay_json}" Run Code)
string(JSON version GET "${replay_json}" Run ComparisonVersion)
string(JSON first_signal GET "${replay_json}" Records 0 SignalUtc)
string(JSON first_exit GET "${replay_json}" Records 0 ExitReceivedUtc)
math(EXPR first_horizon_seconds "(${first_exit} - ${first_signal}) / 10000000")
if(NOT source_bars EQUAL 350 OR NOT used_bars EQUAL 350 OR NOT record_count EQUAL 139 OR
   NOT code STREQUAL "SYNTHETIC" OR NOT version EQUAL 7 OR NOT first_horizon_seconds EQUAL 300)
    message(FATAL_ERROR "Unexpected futures replay output")
endif()
