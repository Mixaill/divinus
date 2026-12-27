#!/bin/sh
set -eu
src="$PROJECT_ROOT/src"
${CC:-cc} ${CFLAGS:--std=gnu99} -I"$src" -ffunction-sections -fdata-sections \
    "$TEST_DIR/image_test.c" "$src/region.c" "$src/lib/spng.c" \
    "$src/lib/miniz/miniz.c" "$src/lib/miniz/miniz_tinfl.c" "$src/lib/miniz/miniz_tdef.c" \
    -Wl,--gc-sections -lm -o image_test
./image_test
