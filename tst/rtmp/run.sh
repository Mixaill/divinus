#!/bin/sh
set -eu
src="$PROJECT_ROOT/src"
${CC:-cc} ${CFLAGS:--std=gnu99} -I"$src" "$TEST_DIR/rtmp_test.c" \
    "$src/rtmp.c" "$src/fmt/flv.c" "$src/fmt/amf.c" "$src/fmt/bitbuf.c" \
    "$src/hal/tools.c" -lm -pthread -o rtmp_test
./rtmp_test
