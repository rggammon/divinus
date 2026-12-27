#include <assert.h>
#include <stdarg.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <poll.h>
#include <linux/videodev2.h>
#include <dirent.h>

static DIR *fake_opendir(const char *path);
static struct dirent *fake_readdir(DIR *dir);
static int fake_closedir(DIR *dir);
static int fake_open(const char *path, int flags, ...);
static int fake_ioctl(int fd, unsigned long op, ...);
static int fake_poll(struct pollfd *p, nfds_t count, int timeout);
static int fake_close(int fd);
static int fake_munmap(void *data, size_t size);
#define ioctl fake_ioctl
#define poll fake_poll
#define close fake_close
#define munmap fake_munmap
#define opendir fake_opendir
#define readdir fake_readdir
#define closedir fake_closedir
#define open fake_open
#include "../../src/hal/plus/gm8126_v4l2.c"
#undef ioctl
#undef poll
#undef close
#undef munmap
#undef opendir
#undef readdir
#undef closedir
#undef open

static int step, corrupt, stops, closes, unmapped;
static unsigned char encoded[256];
static int dir_index;
static int auto_query_error, auto_set_error, manual_sets;

static DIR *fake_opendir(const char *path)
{
    assert(!strcmp(path, "/sys/class/video4linux"));
    dir_index = 0;
    return (DIR *)&dir_index;
}

static struct dirent *fake_readdir(DIR *dir)
{
    static struct dirent entry;
    (void)dir;
    if (dir_index == 2) return NULL;
    strcpy(entry.d_name, dir_index++ ? "video47" : "video3");
    return &entry;
}

static int fake_closedir(DIR *dir) { (void)dir; return 0; }
static int fake_open(const char *path, int flags, ...)
{
    (void)flags;
    if (!strcmp(path, "/dev/video47")) return 301;
    assert(!strcmp(path, "/dev/video3"));
    return 302;
}

static int fake_ioctl(int fd, unsigned long op, ...)
{
    va_list args;
    va_start(args, op);
    void *arg = va_arg(args, void *);
    va_end(args);
    struct v4l2_buffer *b = arg;
    if (op == VIDIOC_QUERYCTRL) {
        struct v4l2_queryctrl *q = arg;
        assert(q->id == V4L2_CID_EXPOSURE_AUTO || q->id == V4L2_CID_AUTOGAIN);
        if (auto_query_error) { errno = auto_query_error; return -1; }
        return 0;
    }
    if (op == VIDIOC_S_CTRL) {
        struct v4l2_control *c = arg;
        assert((c->id == V4L2_CID_EXPOSURE_AUTO && c->value == V4L2_EXPOSURE_MANUAL) ||
            (c->id == V4L2_CID_AUTOGAIN && c->value == 0));
        if (auto_set_error) { errno = auto_set_error; return -1; }
        manual_sets++;
        return 0;
    }
    if (op == VIDIOC_QUERYCAP) {
        struct v4l2_capability *cap = arg;
        strcpy((char *)cap->driver, fd == 301 ? "gm-cap020" : "gm-mcp200");
        strcpy((char *)cap->card, fd == 301 ? "GM8126 capture" : "GM8126 H.264 encoder");
        cap->capabilities = V4L2_CAP_DEVICE_CAPS;
        cap->device_caps = V4L2_CAP_STREAMING |
            (fd == 301 ? V4L2_CAP_VIDEO_CAPTURE : V4L2_CAP_VIDEO_M2M);
        return 0;
    }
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

static int fake_close(int fd) { assert(fd >= 101 && fd <= 302); closes++; return 0; }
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
    assert(gm8126_find_video("gm-cap020", "GM8126 capture") == 301);
    assert(gm8126_find_video("gm-mcp200", "GM8126 H.264 encoder") == 302);
    assert(gm8126_manual_controls(101, 1, 1) == 0 && manual_sets == 2);
    assert(gm8126_manual_controls(101, 0, 1) == 0 && manual_sets == 3);
    auto_query_error = EINVAL;
    assert(gm8126_manual_controls(101, 1, 1) == 0 && manual_sets == 3);
    auto_query_error = EIO;
    assert(gm8126_manual_controls(101, 1, 1) == -1 && errno == EIO);
    auto_query_error = 0;
    auto_set_error = EIO;
    assert(gm8126_manual_controls(101, 1, 1) == -1 && errno == EIO);
    auto_set_error = 0;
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
