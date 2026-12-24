#!/bin/sh
set -eu
CC=${CC:-cc}
CFLAGS=${CFLAGS:--std=gnu11 -O1 -g -Wall -Wextra}
$CC $CFLAGS -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -I"$PROJECT_ROOT/src" "$TEST_DIR/v4l2_test.c" -pthread -o v4l2_test
./v4l2_test
$CC $CFLAGS -Wno-unused-function -ffunction-sections -fdata-sections \
    -Wl,--gc-sections -I"$PROJECT_ROOT/src" "$TEST_DIR/pack_test.c" \
    -pthread -o pack_test
./pack_test
$CC $CFLAGS -Wno-unused-function -Wno-sign-compare -ffunction-sections \
    -fdata-sections -Wl,--gc-sections -I"$PROJECT_ROOT/src" \
    "$TEST_DIR/rtsp_test.c" "$PROJECT_ROOT/src/rtsp/mime.c" \
    "$PROJECT_ROOT/src/hal/tools.c" -pthread -o rtsp_test
./rtsp_test
$CC $CFLAGS -Wno-unused-function -Wno-sign-compare -ffunction-sections \
    -fdata-sections -Wl,--gc-sections -I"$PROJECT_ROOT/src" \
    "$TEST_DIR/rtsp_io_test.c" "$PROJECT_ROOT/src/rtsp/mime.c" \
    "$PROJECT_ROOT/src/hal/tools.c" -pthread -o rtsp_io_test
./rtsp_io_test
