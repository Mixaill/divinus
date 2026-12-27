#!/bin/sh
set -eu
src="$PROJECT_ROOT/src"
${CC:-cc} ${CFLAGS:--std=gnu99} -I"$src" -ffunction-sections -fdata-sections \
    "$TEST_DIR/put_test.c" "$src/http_post.c" "$src/hal/tools.c" \
    -Wl,--gc-sections,--wrap=connect,--wrap=send,--wrap=recv -lm -o put_test
./put_test
