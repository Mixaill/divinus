#!/bin/sh
set -eu
src="$PROJECT_ROOT/src"
${CC:-cc} ${CFLAGS:--std=gnu99} -I"$src" "$TEST_DIR/record_test.c" \
    "$src/record.c" "$src/fmt/mp4.c" "$src/fmt/bitbuf.c" \
    "$src/fmt/moov.c" "$src/fmt/moof.c" -lpthread -o record_test
./record_test
