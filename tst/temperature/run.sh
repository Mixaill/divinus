#!/bin/sh
set -eu
src="$PROJECT_ROOT/src"
${CC:-cc} ${CFLAGS:--std=gnu99 -Wall -Wextra} -DDIVINUS_HISI_V5 \
    -I"$src" -I"$PROJECT_ROOT/tst" "$TEST_DIR/temperature_test.c" \
    "$src/hal/support.c" "$src/hal/hisi/v5_temperature.c" \
    -Wl,--wrap=fopen -pthread -lm -o temperature_test
./temperature_test
