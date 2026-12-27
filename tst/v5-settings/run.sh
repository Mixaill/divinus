#!/bin/sh
set -eu
src="$PROJECT_ROOT/src"
${CC:-cc} ${CFLAGS:--std=gnu99 -Wall -Wextra} -DDIVINUS_HISI_V5 \
    -I"$src" -I"$PROJECT_ROOT/tst" "$TEST_DIR/settings_test.c" \
    "$src/hal/hisi/v5_settings.c" -Wl,--wrap=rename -o settings_test
./settings_test
