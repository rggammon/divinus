#include <assert.h>
#include <stdarg.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <poll.h>
#include <linux/videodev2.h>

static int fake_ioctl(int fd, unsigned long op, ...);
static int fake_poll(struct pollfd *p, nfds_t count, int timeout);
static int fake_close(int fd);
static int fake_munmap(void *data, size_t size);
#define ioctl fake_ioctl
#define poll fake_poll
#define close fake_close
#define munmap fake_munmap
#include "../../src/hal/plus/gm8126_v4l2.c"
#undef ioctl
#undef poll
#undef close
#undef munmap

static int step, corrupt, stops, closes, unmapped;
static unsigned char encoded[256];

static int fake_ioctl(int fd, unsigned long op, ...)
{
    va_list args;
    va_start(args, op);
    void *arg = va_arg(args, void *);
    va_end(args);
    struct v4l2_buffer *b = arg;
    if (op == VIDIOC_STREAMOFF) {
        int type = *(int *)arg;
        if (stops == 0) assert(fd == 101 && type == V4L2_BUF_TYPE_VIDEO_CAPTURE);
        if (stops == 1) assert(fd == 102 && type == V4L2_BUF_TYPE_VIDEO_OUTPUT);
        stops++;
        return 0;
    }
    if (fd == 101 && op == VIDIOC_DQBUF) {
        assert(step++ == 0);
        b->index = 2;
        b->bytesused = GM8126_RAW_SIZE;
        b->timestamp.tv_sec = 10;
        b->timestamp.tv_usec = 33320;
        b->sequence = 44;
    } else if (fd == 102 && op == VIDIOC_QBUF && b->type == V4L2_BUF_TYPE_VIDEO_OUTPUT) {
        assert(step++ == 1);
        assert(b->memory == V4L2_MEMORY_DMABUF && b->m.fd == 203);
        assert(b->bytesused == GM8126_RAW_SIZE && b->timestamp.tv_usec == 33320);
    } else if (fd == 102 && op == VIDIOC_DQBUF && b->type == V4L2_BUF_TYPE_VIDEO_CAPTURE) {
        assert(step++ == 2);
        b->index = 0;
        b->bytesused = 128;
        b->flags = corrupt ? V4L2_BUF_FLAG_ERROR : V4L2_BUF_FLAG_KEYFRAME;
    } else if (fd == 102 && op == VIDIOC_DQBUF && b->type == V4L2_BUF_TYPE_VIDEO_OUTPUT) {
        assert(step++ == 3);
    } else if (fd == 101 && op == VIDIOC_QBUF) {
        assert(step++ == 4);
        assert(b->index == 2);
    } else if (fd == 102 && op == VIDIOC_QBUF && b->type == V4L2_BUF_TYPE_VIDEO_CAPTURE) {
        assert(step++ == 5);
        assert(b->index == 0);
    } else {
        assert(!"unexpected ioctl");
    }
    return 0;
}

static int fake_poll(struct pollfd *p, nfds_t count, int timeout)
{
    assert(count == 1 && timeout == 2000);
    p->revents = POLLIN;
    return 1;
}

static int fake_close(int fd) { assert(fd >= 101 && fd <= 204); closes++; return 0; }
static int fake_munmap(void *data, size_t size)
{
    assert(data == encoded && size == sizeof(encoded));
    unmapped++;
    return 0;
}

static void setup(void)
{
    capfd = 101;
    encfd = 102;
    for (int i = 0; i < RAW_BUFS; i++) rawfd[i] = 201 + i;
    raw_count = 4;
    coded_count = 1;
    coded[0].data = encoded;
    coded[0].length = sizeof(encoded);
    cap_on = enc_out_on = enc_cap_on = 1;
    step = stops = closes = unmapped = 0;
}

int main(void)
{
    static const char compatible[] = "trendnet,tv-ip862ic\0grainmedia,gm8126";
    assert(gm8126_compatible(compatible, sizeof(compatible)));
    assert(!gm8126_compatible("grainmedia,gm8126-other", 23));
    assert(!gm8126_compatible("grainmedia,gm8126", 16));
    assert(!gm8126_compatible("other,gm8126", sizeof("other,gm8126")));
    setup();
    gm8126_frame frame;
    assert(gm8126_encode(&frame) == 0);
    assert(step == 5);
    assert(frame.data == encoded && frame.length == 128);
    assert(frame.timestamp == 10033320 && frame.sequence == 44);
    assert(gm8126_encoded_release(frame.index) == 0 && step == 6);
    gm8126_cleanup();
    assert(stops == 3 && closes == 6 && unmapped == 1);
    gm8126_cleanup();
    assert(stops == 3 && closes == 6 && unmapped == 1);
    setup();
    corrupt = 1;
    assert(gm8126_encode(&frame) == -1);
    assert(stops == 3 && closes == 6 && unmapped == 1);
    assert(capfd == -1 && encfd == -1);
    puts("GM8126: exact detection, DMABUF ownership, timestamps and error cleanup pass");
}
