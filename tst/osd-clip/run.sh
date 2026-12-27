#!/bin/sh
set -eu
src="$PROJECT_ROOT/src"
${CC:-cc} ${CFLAGS:--std=gnu99} -I"$src" -ffunction-sections -fdata-sections \
    "$TEST_DIR/clip_test.c" "$src/text.c" -Wl,--gc-sections -lm -o clip_test
./clip_test
