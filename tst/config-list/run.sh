#!/bin/sh
set -eu
src="$PROJECT_ROOT/src"
${CC:-cc} ${CFLAGS:--std=gnu99} -I"$src" "$TEST_DIR/list_test.c" \
    "$src/hal/config.c" "$src/hal/tools.c" -lm -o list_test
./list_test
