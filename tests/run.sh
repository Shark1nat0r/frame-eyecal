#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
tools/nlohmann-json.sh
flags="-std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined"
# shellcheck disable=SC2086 # flags split on purpose
tools/compile-par.sh build/test-obj tests/*.cpp \
    src/common.cpp src/link.cpp src/test_result.cpp src/gaze_test.cpp src/tracker_log.cpp src/update.cpp \
    src/playground.cpp src/tracker_record.cpp src/custom_fit.cpp \
    src/custom_cal.cpp src/tracker_switch.cpp src/proc.cpp src/settings_file.cpp src/canvas.cpp \
    -- $flags -isystem build/json -I/usr/include/freetype2
# shellcheck disable=SC2086
"${CXX:-g++}" $flags -o build/tests build/test-obj/*.o -lfreetype -lpng16
build/tests
tests/tracker_script_test.sh
