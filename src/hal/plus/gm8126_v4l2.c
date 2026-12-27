#include "gm8126_v4l2.h"

#include <dirent.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#define RAW_BUFS 4
#define CODED_BUFS 2

static int capfd = -1, encfd = -1;
static int rawfd[RAW_BUFS] = {-1, -1, -1, -1};
static struct {
    void *data;
    size_t length;
} coded[CODED_BUFS];
static unsigned int raw_count, coded_count;
static int cap_on, enc_out_on, enc_cap_on;
static struct v4l2_pix_format capture_format;

static int gm_ioctl(int fd, unsigned long op, void *arg)
{
    int ret;
    do ret = ioctl(fd, op, arg); while (ret < 0 && errno == EINTR);
    return ret;
}

int gm8126_manual_controls(int fd, int exposure, int gain)
{
    const struct v4l2_control modes[] = {
        {.id = V4L2_CID_EXPOSURE_AUTO, .value = V4L2_EXPOSURE_MANUAL},
        {.id = V4L2_CID_AUTOGAIN, .value = 0}
    };
    for (unsigned int i = 0; i < 2; i++) {
        struct v4l2_queryctrl query = {.id = modes[i].id};
        struct v4l2_control mode = modes[i];
        if (!(i ? gain : exposure)) continue;
        if (gm_ioctl(fd, VIDIOC_QUERYCTRL, &query) < 0) {
            if (errno == EINVAL) continue;
            return -1;
        }
        if (query.flags & V4L2_CTRL_FLAG_DISABLED) continue;
        if (gm_ioctl(fd, VIDIOC_S_CTRL, &mode) < 0) return -1;
    }
    return 0;
}

int gm8126_compatible(const char *data, size_t length)
{
    static const char match[] = "grainmedia,gm8126";
    for (size_t i = 0; i < length;) {
        const char *end = memchr(data + i, 0, length - i);
        if (!end)
            return 0;
        size_t size = end - (data + i);
        if (size == sizeof(match) - 1 && !memcmp(data + i, match, size))
            return 1;
        i += size + 1;
    }
    return 0;
}

int gm8126_find_video(const char *driver, const char *card)
{
    DIR *dir = opendir("/sys/class/video4linux");
    struct dirent *entry;
    int found = -1;

    if (!dir)
        return -1;
    while ((entry = readdir(dir))) {
        char path[512];
        struct v4l2_capability cap = {0};
        if (strncmp(entry->d_name, "video", 5))
            continue;
        snprintf(path, sizeof(path), "/dev/%s", entry->d_name);
        int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0 || gm_ioctl(fd, VIDIOC_QUERYCAP, &cap) < 0) {
            int error = errno;
            if (fd >= 0) close(fd);
            if (found >= 0) close(found);
            closedir(dir);
            errno = error;
            return -1;
        }
        if (strncmp((char *)cap.driver, driver, sizeof(cap.driver)) ||
            strncmp((char *)cap.card, card, sizeof(cap.card))) {
            close(fd);
            continue;
        }
        unsigned int caps = cap.capabilities & V4L2_CAP_DEVICE_CAPS ?
            cap.device_caps : cap.capabilities;
        unsigned int required = V4L2_CAP_STREAMING |
            (!strcmp(driver, "gm-mcp200") ? V4L2_CAP_VIDEO_M2M : V4L2_CAP_VIDEO_CAPTURE);
        if (found >= 0 || (caps & required) != required) {
            close(fd);
            if (found >= 0) close(found);
            closedir(dir);
            errno = ENODEV;
            return -1;
        }
        found = fd;
        HAL_INFO("gm8126", "%s: %s (%s)\n", path, cap.card, cap.driver);
    }
    closedir(dir);
    if (found < 0) errno = ENODEV;
    return found;
}

static void stop_queue(int fd, int type, int *active)
{
    if (*active && gm_ioctl(fd, VIDIOC_STREAMOFF, &type) < 0)
        HAL_DANGER("gm8126", "STREAMOFF type %d: %s\n", type, strerror(errno));
    *active = 0;
}

void gm8126_cleanup(void)
{
    stop_queue(capfd, V4L2_BUF_TYPE_VIDEO_CAPTURE, &cap_on);
    stop_queue(encfd, V4L2_BUF_TYPE_VIDEO_OUTPUT, &enc_out_on);
    stop_queue(encfd, V4L2_BUF_TYPE_VIDEO_CAPTURE, &enc_cap_on);
    if (encfd >= 0) {
        if (close(encfd) < 0)
            HAL_DANGER("gm8126", "Closing encoder: %s\n", strerror(errno));
        encfd = -1;
    }
    for (unsigned int i = 0; i < CODED_BUFS; i++) {
        if (coded[i].data && munmap(coded[i].data, coded[i].length) < 0)
            HAL_DANGER("gm8126", "Unmapping coded buffer: %s\n", strerror(errno));
        coded[i].data = NULL;
        coded[i].length = 0;
    }
    for (unsigned int i = 0; i < RAW_BUFS; i++) {
        if (rawfd[i] >= 0 && close(rawfd[i]) < 0)
            HAL_DANGER("gm8126", "Closing DMABUF: %s\n", strerror(errno));
        rawfd[i] = -1;
    }
    if (capfd >= 0) {
        if (close(capfd) < 0)
            HAL_DANGER("gm8126", "Closing capture: %s\n", strerror(errno));
        capfd = -1;
    }
    raw_count = coded_count = 0;
}

static int fail(const char *operation)
{
    int error = errno;
    HAL_DANGER("gm8126", "%s: %s\n", operation, strerror(error));
    gm8126_cleanup();
    errno = error;
    return -1;
}

static int raw_requeue(unsigned int index)
{
    struct v4l2_buffer b = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
        .memory = V4L2_MEMORY_MMAP,
        .index = index
    };
    return gm_ioctl(capfd, VIDIOC_QBUF, &b);
}

int gm8126_capture_open(void)
{
    struct v4l2_format f = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE};
    struct v4l2_requestbuffers rb = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
        .memory = V4L2_MEMORY_MMAP, .count = RAW_BUFS
    };
    if (capfd >= 0) {
        errno = EBUSY;
        return fail("Capture already open");
    }
    capfd = gm8126_find_video("gm-cap020", "GM8126 capture");
    if (capfd < 0)
        return fail("Finding capture");
    f.fmt.pix.width = GM8126_WIDTH;
    f.fmt.pix.height = GM8126_HEIGHT;
    f.fmt.pix.pixelformat = V4L2_PIX_FMT_UYVY;
    f.fmt.pix.field = V4L2_FIELD_NONE;
    if (gm_ioctl(capfd, VIDIOC_S_FMT, &f) < 0)
        return fail("Capture format");
    if (f.fmt.pix.width != GM8126_WIDTH || f.fmt.pix.height != GM8126_HEIGHT ||
        f.fmt.pix.pixelformat != V4L2_PIX_FMT_UYVY ||
        f.fmt.pix.bytesperline != GM8126_WIDTH * 2 ||
        f.fmt.pix.sizeimage != GM8126_RAW_SIZE) {
        errno = EINVAL;
        return fail("Capture must be packed 1280x720 UYVY");
    }
    capture_format = f.fmt.pix;
    if (gm_ioctl(capfd, VIDIOC_REQBUFS, &rb) < 0)
        return fail("Allocating capture buffers");
    if (rb.count != RAW_BUFS) {
        errno = ENOMEM;
        return fail("Capture needs four buffers");
    }
    raw_count = rb.count;
    for (unsigned int i = 0; i < raw_count; i++) {
        struct v4l2_exportbuffer exp = {
            .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
            .index = i, .flags = O_CLOEXEC | O_RDWR
        };
        if (gm_ioctl(capfd, VIDIOC_EXPBUF, &exp) < 0)
            return fail("Exporting capture DMABUF");
        rawfd[i] = exp.fd;
        if (raw_requeue(i) < 0)
            return fail("Queueing capture buffer");
    }
    return 0;
}

static int set_control(unsigned int id, int value)
{
    struct v4l2_control c = {.id = id, .value = value};
    return gm_ioctl(encfd, VIDIOC_S_CTRL, &c);
}

int gm8126_encoder_open(const hal_vidconfig *config)
{
    struct v4l2_format f = {.type = V4L2_BUF_TYPE_VIDEO_OUTPUT};
    struct v4l2_streamparm parm = {.type = V4L2_BUF_TYPE_VIDEO_OUTPUT};
    struct v4l2_requestbuffers rb = {
        .type = V4L2_BUF_TYPE_VIDEO_OUTPUT,
        .memory = V4L2_MEMORY_DMABUF, .count = 1
    };
    encfd = gm8126_find_video("gm-mcp200", "GM8126 H.264 encoder");
    if (encfd < 0)
        return fail("Finding encoder");
    f.fmt.pix = capture_format;
    if (gm_ioctl(encfd, VIDIOC_S_FMT, &f) < 0)
        return fail("Encoder input format");
    if (f.fmt.pix.width != GM8126_WIDTH || f.fmt.pix.height != GM8126_HEIGHT ||
        f.fmt.pix.pixelformat != V4L2_PIX_FMT_UYVY ||
        f.fmt.pix.bytesperline != GM8126_WIDTH * 2) {
        errno = EINVAL;
        return fail("Encoder input format");
    }
    f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    f.fmt.pix.pixelformat = V4L2_PIX_FMT_H264;
    if (gm_ioctl(encfd, VIDIOC_S_FMT, &f) < 0)
        return fail("Encoder H.264 format");
    if (f.fmt.pix.width != GM8126_WIDTH || f.fmt.pix.height != GM8126_HEIGHT ||
        f.fmt.pix.pixelformat != V4L2_PIX_FMT_H264) {
        errno = EINVAL;
        return fail("Encoder H.264 format");
    }
    parm.parm.output.timeperframe.numerator = 1;
    parm.parm.output.timeperframe.denominator = 30;
    if (gm_ioctl(encfd, VIDIOC_S_PARM, &parm) < 0 ||
        set_control(V4L2_CID_MPEG_VIDEO_BITRATE, config->bitrate * 1000) < 0 ||
        set_control(V4L2_CID_MPEG_VIDEO_GOP_SIZE, config->gop) < 0 ||
        set_control(V4L2_CID_MPEG_VIDEO_FRAME_RC_ENABLE, 1) < 0 ||
        set_control(V4L2_CID_MPEG_VIDEO_H264_PROFILE,
            V4L2_MPEG_VIDEO_H264_PROFILE_BASELINE) < 0)
        return fail("Encoder timing/bitrate/GOP/profile");
    if (gm_ioctl(encfd, VIDIOC_REQBUFS, &rb) < 0 || !rb.count)
        return fail("Allocating encoder DMABUF slots");
    rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    rb.memory = V4L2_MEMORY_MMAP;
    rb.count = CODED_BUFS;
    if (gm_ioctl(encfd, VIDIOC_REQBUFS, &rb) < 0)
        return fail("Allocating coded buffers");
    if (rb.count != CODED_BUFS) {
        errno = ENOMEM;
        return fail("Encoder needs two coded buffers");
    }
    coded_count = rb.count;
    for (unsigned int i = 0; i < coded_count; i++) {
        struct v4l2_buffer b = {
            .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
            .memory = V4L2_MEMORY_MMAP, .index = i
        };
        if (gm_ioctl(encfd, VIDIOC_QUERYBUF, &b) < 0)
            return fail("Querying coded buffer");
        void *data = mmap(NULL, b.length, PROT_READ | PROT_WRITE,
            MAP_SHARED, encfd, b.m.offset);
        if (data == MAP_FAILED)
            return fail("Mapping coded buffer");
        coded[i].data = data;
        coded[i].length = b.length;
        if (gm8126_encoded_release(i) < 0)
            return fail("Queueing coded buffer");
    }
    return 0;
}

int gm8126_stream_start(void)
{
    int type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    if (gm_ioctl(encfd, VIDIOC_STREAMON, &type) < 0)
        return fail("Starting encoder input");
    enc_out_on = 1;
    type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (gm_ioctl(encfd, VIDIOC_STREAMON, &type) < 0)
        return fail("Starting coded output");
    enc_cap_on = 1;
    HAL_INFO("gm8126", "Starting capture; waiting for the ISP input-clock proof...\n");
    if (gm_ioctl(capfd, VIDIOC_STREAMON, &type) < 0)
        return fail("Starting capture");
    cap_on = 1;
    return 0;
}

static int wait_ready(int fd)
{
    struct pollfd p = {.fd = fd, .events = POLLIN};
    int ret;
    do ret = poll(&p, 1, 2000); while (ret < 0 && errno == EINTR);
    if (ret > 0 && (p.revents & POLLIN) && !(p.revents & (POLLERR | POLLHUP | POLLNVAL)))
        return 0;
    if (!ret) errno = ETIMEDOUT;
    else if (ret > 0) errno = EIO;
    return -1;
}

int gm8126_encode(gm8126_frame *frame)
{
    struct v4l2_buffer raw = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP
    };
    struct v4l2_buffer out = {
        .type = V4L2_BUF_TYPE_VIDEO_OUTPUT, .memory = V4L2_MEMORY_DMABUF
    };
    struct v4l2_buffer dst = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP
    };
    if (wait_ready(capfd) < 0 || gm_ioctl(capfd, VIDIOC_DQBUF, &raw) < 0)
        return fail("Dequeueing capture");
    if (raw.index >= raw_count || raw.bytesused != GM8126_RAW_SIZE ||
        (raw.flags & V4L2_BUF_FLAG_ERROR)) {
        errno = EIO;
        return fail("Invalid capture buffer");
    }
    out.index = 0;
    out.m.fd = rawfd[raw.index];
    out.length = GM8126_RAW_SIZE;
    out.bytesused = raw.bytesused;
    out.timestamp = raw.timestamp;
    out.field = V4L2_FIELD_NONE;
    if (gm_ioctl(encfd, VIDIOC_QBUF, &out) < 0 ||
        wait_ready(encfd) < 0 ||
        gm_ioctl(encfd, VIDIOC_DQBUF, &dst) < 0 ||
        gm_ioctl(encfd, VIDIOC_DQBUF, &out) < 0)
        return fail("Encoding DMABUF");
    if (dst.index >= coded_count || !dst.bytesused ||
        dst.bytesused > coded[dst.index].length ||
        (dst.flags & V4L2_BUF_FLAG_ERROR) || (out.flags & V4L2_BUF_FLAG_ERROR)) {
        errno = EIO;
        return fail("Invalid encoded buffer");
    }
    if (raw_requeue(raw.index) < 0)
        return fail("Recycling capture after encoder completion");
    frame->data = coded[dst.index].data;
    frame->length = dst.bytesused;
    frame->timestamp = (uint64_t)raw.timestamp.tv_sec * 1000000 + raw.timestamp.tv_usec;
    frame->sequence = raw.sequence;
    frame->flags = dst.flags;
    frame->index = dst.index;
    return 0;
}

int gm8126_encoded_release(unsigned int index)
{
    struct v4l2_buffer b = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
        .memory = V4L2_MEMORY_MMAP, .index = index
    };
    return gm_ioctl(encfd, VIDIOC_QBUF, &b);
}

int gm8126_force_keyframe(void)
{
    return set_control(V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME, 0);
}
