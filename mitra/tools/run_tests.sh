#!/usr/bin/env bash
# Every PC test of Mitra in one go (2026-12-25), from Git Bash on the PC:
#     bash mitra/tools/run_tests.sh            (all)
#     bash mitra/tools/run_tests.sh py         (only the Python ones: no Docker needed)
# Head (this repo): the C++ tests in the ESP-IDF Docker image (no g++ on Windows). Server (MitraByj, next to this
# repo): lesson engine, answer matching, camera top-down / drawing check / clean places. Not here: the intent test
# (MitraByj server/tests/intent20_own.py: needs Ollama + the container, takes minutes) and anything that needs the robot (mitra/tools/say_test.py).
set -u
HEAD="$(cd "$(dirname "$0")/../.." && pwd)"
SERVER="${MITRA_SERVER:-/c/MitraLearn/MitraByj/head/server}"
PY="${MITRA_PY:-/c/Users/manik/AppData/Local/Programs/Python/Python314/python.exe}"   # needs numpy, Pillow, PyYAML
IDF_IMAGE="${MITRA_IDF_IMAGE:-espressif/idf:release-v6.1}"
fails=0

run() {   # run <name> <command...>
    local name="$1"; shift
    if out="$("$@" 2>&1)"; then
        echo "ok    $name: $(echo "$out" | tail -1)"
    else
        echo "FAIL  $name"; echo "$out" | tail -15 | sed 's/^/      /'
        fails=$((fails + 1))
    fi
}

if [ "${1:-all}" != "py" ]; then
    # MSYS_NO_PATHCONV: Git Bash would turn the container paths (/h) into Windows paths
    run "head grbl (C++)" env MSYS_NO_PATHCONV=1 docker run --rm -v "$(cygpath -w "$HEAD"):/h" -w /h "$IDF_IMAGE" bash -c \
        "g++ -std=c++20 -O1 -Wall -I main/boards/mitra-head mitra/tests/test_grbl.cc -o /tmp/tg && /tmp/tg"
    run "head plan (C++)" env MSYS_NO_PATHCONV=1 docker run --rm -v "$(cygpath -w "$HEAD"):/h" -w /h "$IDF_IMAGE" bash -c \
        "g++ -std=c++20 -O1 -Wall -I mitra/tests/stubs -I main/boards/mitra-head mitra/tests/test_plan.cc -o /tmp/tp && /tmp/tp"
fi
run "server lesson engine" bash -c "cd '$SERVER' && '$PY' lesson/test_lesson.py"
run "server maths curriculum" bash -c "cd '$SERVER' && '$PY' lesson/test_curriculum.py"
run "server handwriting practice" bash -c "cd '$SERVER' && '$PY' lesson/test_handwriting.py"
run "server child profiles" bash -c "cd '$SERVER' && '$PY' lesson/test_profiles.py"
run "own server machines" bash -c "cd '$SERVER/../../server' && '$PY' tests/test_machines.py"
run "server answers" bash -c "cd '$SERVER' && '$PY' test_mitra_answers.py"
run "server ASR text cleaning" bash -c "cd '$SERVER' && '$PY' providers/asr/test_mitra_text.py"
run "camera top-down" bash -c "cd '$SERVER/mitra_camera' && '$PY' test_topdown.py"
run "camera drawing check" bash -c "cd '$SERVER/mitra_camera' && '$PY' test_check.py"
run "camera clean places" bash -c "cd '$SERVER/mitra_camera' && '$PY' test_place.py"
run "camera handwriting check" bash -c "cd '$SERVER/mitra_camera' && '$PY' test_handwriting_check.py"

echo
[ "$fails" -eq 0 ] && echo "all tests passed" || echo "$fails test group(s) FAILED"
exit "$fails"
