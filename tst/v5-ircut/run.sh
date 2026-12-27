#!/bin/sh
set -eu
src="$PROJECT_ROOT/src"
${CC:-cc} ${CFLAGS:--std=gnu99 -Wall -Wextra} -DDIVINUS_HISI_V5 \
    -I"$src" -I"$PROJECT_ROOT/tst" "$TEST_DIR/ircut_test.c" \
    "$src/hal/hisi/v5_ircut.c" -Wl,--wrap=open,--wrap=close,--wrap=ioctl,--wrap=nanosleep -o ircut_test
./ircut_test
