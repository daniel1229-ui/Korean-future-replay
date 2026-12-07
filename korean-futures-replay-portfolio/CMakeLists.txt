cmake_minimum_required(VERSION 3.24)
project(KoreanFuturesReplay LANGUAGES CXX)

set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
include(CTest)

find_package(nlohmann_json 3.11 QUIET)
if(NOT TARGET nlohmann_json::nlohmann_json)
    include(FetchContent)
    set(JSON_BuildTests OFF CACHE INTERNAL "Do not build dependency tests")
    FetchContent_Declare(nlohmann_json
        URL https://codeload.github.com/nlohmann/json/tar.gz/refs/tags/v3.12.0
        URL_HASH SHA256=4b92eb0c06d10683f7447ce9406cb97cd4b453be18d7279320f7b2f025c10187
        TLS_VERIFY ON)
    FetchContent_MakeAvailable(nlohmann_json)
endif()
add_executable(futures_replay
    src/futures_replay.cpp
    src/hit_engine.cpp
    src/momentum_engine.cpp
)
target_compile_features(futures_replay PRIVATE cxx_std_20)
target_link_libraries(futures_replay PRIVATE nlohmann_json::nlohmann_json)
if(MSVC)
    target_compile_options(futures_replay PRIVATE /utf-8)
endif()

if(BUILD_TESTING)
    add_test(NAME futures_replay_self_test COMMAND futures_replay --self-test)
    add_test(NAME futures_replay_cli
        COMMAND "${CMAKE_COMMAND}"
            -DREPLAY=$<TARGET_FILE:futures_replay>
            -DFIXTURE_ROOT=${CMAKE_CURRENT_BINARY_DIR}/cli-fixture
            -DCONFIG=${CMAKE_CURRENT_SOURCE_DIR}/sample-run.json
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/replay_cli.cmake"
    )
    add_test(NAME futures_replay_timing_oracle
        COMMAND "${CMAKE_COMMAND}"
            -DREPLAY=$<TARGET_FILE:futures_replay>
            -DFIXTURE_ROOT=${CMAKE_CURRENT_BINARY_DIR}/timing-oracle-fixture
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/timing_oracle.cmake"
    )
    add_test(NAME futures_replay_reject_inputs
        COMMAND "${CMAKE_COMMAND}"
            -DREPLAY=$<TARGET_FILE:futures_replay>
            -DFIXTURE_ROOT=${CMAKE_CURRENT_BINARY_DIR}/bad-input-fixture
            -DCONFIG=${CMAKE_CURRENT_SOURCE_DIR}/sample-run.json
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/replay_bad_input.cmake"
    )
endif()
