#include <assert.h>
#include "../../src/hal/plus/gm8126_hal.c"

int main(void)
{
    unsigned char data[] = {
        0,0,0,1,0x67,0x42,0,0x1f,0x11,
        0,0,1,0x68,0x22,0x33,0x44,
        0,0,0,1,0x65,0x55,0x66,0x77
    };
    gm8126_frame frame = {.data = data, .length = sizeof(data), .timestamp = 1234567};
    hal_vidpack pack;
    assert(make_pack(&frame, &pack) == EXIT_SUCCESS);
    assert(pack.naluCnt == 3 && pack.timestamp == frame.timestamp);
    assert(pack.nalu[0].length == 9 && pack.nalu[1].length == 7);
    assert(pack.nalu[0].type == 7 && pack.nalu[1].type == 8 && pack.nalu[2].type == 5);
    frame.data = data + 16;
    frame.length = sizeof(data) - 16;
    assert(make_pack(&frame, &pack) == EXIT_FAILURE);
    unsigned char truncated[] = {0,0,0,1};
    frame.data = truncated;
    frame.length = sizeof(truncated);
    assert(make_pack(&frame, &pack) == EXIT_FAILURE);
    puts("GM8126: mixed Annex-B start codes, IDR SPS/PPS enforcement and truncated output pass");
}
