#!/bin/sh
set -eu
src="$PROJECT_ROOT/src/fmt"
${CC:-cc} ${CFLAGS:--std=gnu99} -I"$src" "$TEST_DIR/moof_test.c" \
    "$src/moof.c" "$src/bitbuf.c" -o moof_test
./moof_test
