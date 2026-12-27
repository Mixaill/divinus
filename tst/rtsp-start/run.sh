#!/bin/sh
set -eu

CC=${CC:-cc}
CFLAGS=${CFLAGS:--std=gnu99 -Wall -Wno-parentheses}
$CC $CFLAGS -ffunction-sections -fdata-sections -I"$PROJECT_ROOT/src" \
    "$TEST_DIR/start_test.c" "$PROJECT_ROOT/src/hal/tools.c" -pthread -Wl,--gc-sections -o start_test
./start_test
