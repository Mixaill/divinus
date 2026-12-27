#!/bin/sh
set -eu
src="$PROJECT_ROOT/src"
${CC:-cc} ${CFLAGS:--std=gnu99} -I"$src" "$TEST_DIR/udp_test.c" "$src/stream.c" -o udp_test
./udp_test
