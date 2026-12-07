cmake_minimum_required(VERSION 3.24)

if(NOT REPLAY OR NOT FIXTURE_ROOT OR NOT CONFIG)
    message(FATAL_ERROR "Pass -DREPLAY=<futures_replay>, -DFIXTURE_ROOT=<test directory>, and -DCONFIG=<config.json>")
endif()

string(RANDOM LENGTH 16 ALPHABET 0123456789abcdef run_id)
set(scratch "${FIXTURE_ROOT}/bad-input-${run_id}")

function(reject_case name expected_error)
    set(case_dir "${scratch}/${name}")
    file(MAKE_DIRECTORY "${case_dir}/input" "${case_dir}/output")

    # Remaining arguments come in filename/content pairs. Use ARGV to preserve
    # empty content for the empty-file case.
    set(argument 2)
    while(argument LESS ARGC)
        set(filename "${ARGV${argument}}")
        math(EXPR argument "${argument} + 1")
        file(WRITE "${case_dir}/input/${filename}" "${ARGV${argument}}")
        math(EXPR argument "${argument} + 1")
    endwhile()

    execute_process(
        COMMAND "${REPLAY}" "${case_dir}/input" "${case_dir}/output" "${CONFIG}"
        RESULT_VARIABLE status
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
    )
    if(NOT "${status}" MATCHES "^[1-9][0-9]*$")
        message(FATAL_ERROR "${name}: expected a nonzero exit code, got ${status}\n${stdout}${stderr}")
    endif()
    string(FIND "${stderr}" "${expected_error}" error_position)
    if(error_position EQUAL -1)
        message(FATAL_ERROR "${name}: expected '${expected_error}' on stderr, got '${stderr}'")
    endif()
    if(EXISTS "${case_dir}/output/replay.json")
        message(FATAL_ERROR "${name}: rejected input created replay.json")
    endif()
endfunction()

set(header "TimeKst,Open,High,Low,Close,Volume\n")
set(first "2026-01-05 08:46:00,1000,1002,999,1001,12\n")
set(second "2026-01-05 08:47:00,1001,1003,1000,1002,10\n")
set(third "2026-01-05 08:48:00,1002,1004,1001,1003,18\n")
set(fourth "2026-01-05 08:49:00,1003,1004,1002,1003,6\n")

reject_case(empty_csv "could not read CSV header" "empty-1m.csv" "")
reject_case(missing_header "unexpected CSV schema" "bars-1m.csv" "${first}${second}")
reject_case(wrong_header "unexpected CSV schema" "bars-1m.csv"
    "TimeKst,Open,High,Low,Close,VolumeOther,Source\n${first}")
reject_case(short_header "unexpected CSV schema" "bars-1m.csv"
    "TimeKst,Open,High,Low,Close\n${first}")
reject_case(short_row "missing CSV fields" "bars-1m.csv"
    "${header}${first}2026-01-05 08:47:00,1001,1003,1000,1002\n")
reject_case(quoted_comma "quoted CSV fields are not supported in the replay columns" "bars-1m.csv"
    "${header}2026-01-05 08:46:00,1000,\"1002,1003\",999,1001,12\n")

reject_case(duplicate_across_files "duplicate minute timestamp"
    "a-1m.csv" "${header}${third}${second}${first}"
    "z-1m.csv" "${header}${fourth}${second}")
reject_case(duplicate_within_file "duplicate minute timestamp"
    "bars-1m.csv" "${header}${second}${third}${first}${second}")

reject_case(nonzero_seconds "expected minute-aligned KST timestamp" "bars-1m.csv"
    "${header}${first}2026-01-05 08:47:01,1001,1003,1000,1002,10\n")
reject_case(wrong_timestamp_format "expected KST timestamp yyyy-MM-dd HH:mm:ss" "bars-1m.csv"
    "${header}2026-01-05T08:46:00,1000,1002,999,1001,12\n")

set(price_error "open and close must be finite and positive")
foreach(price IN ITEMS oops nan inf 0 -1 "")
    if(price STREQUAL "")
        set(label blank)
    else()
        set(label "${price}")
    endif()
    reject_case("invalid_open_${label}" "${price_error}" "bars-1m.csv"
        "${header}${first}2026-01-05 08:47:00,${price},1003,1000,1002,10\n")
    reject_case("invalid_close_${label}" "${price_error}" "bars-1m.csv"
        "${header}${first}2026-01-05 08:47:00,1001,1003,1000,${price},10\n")
endforeach()

reject_case(no_files "no minute bars found in *-1m.csv files")
reject_case(no_matching_files "no minute bars found in *-1m.csv files"
    "daily.csv" "${header}${first}")
reject_case(no_session_bars "no bars in the regular replay window" "bars-1m.csv"
    "${header}2026-01-05 08:45:00,1000,1002,999,1001,12\n2026-01-05 15:36:00,1001,1003,1000,1002,10\n")

file(REMOVE_RECURSE "${scratch}")
