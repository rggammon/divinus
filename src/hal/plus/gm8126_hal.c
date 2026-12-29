#include "gm8126_hal.h"
#include "../../app_config.h"

#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <linux/videodev2.h>
#include <pthread.h>
#include <sys/ioctl.h>

hal_chnstate gm8126_state[1];
int (*gm8126_vid_cb)(char, hal_vidstream *);
int gm8126_failed;
static unsigned int idr_requested;

int gm8126_system_identify(void)
{
    char compat[512];
    FILE *file = fopen("/proc/device-tree/compatible", "rb");
    if (!file)
        return 0;
    size_t size = fread(compat, 1, sizeof(compat), file);
    int valid = !ferror(file) && size < sizeof(compat) && gm8126_compatible(compat, size);
    fclose(file);
    if (!valid)
        return 0;
    plat = HAL_PLATFORM_GM8126;
    strcpy(chip, "GM8126");
    strcpy(family, "grainmedia-v4l2");
    chnCount = 1;
    chnState = gm8126_state;
    vid_thread = gm8126_video_thread;
    return 1;
}

int gm8126_config_validate(void)
{
    if (app_config.watchdog)
        HAL_ERROR("gm8126", "Set system.watchdog: 0; the external feeder owns /dev/watchdog.\n");
    if (app_config.audio_enable || app_config.osd_enable || app_config.mjpeg_enable ||
        app_config.jpeg_enable || app_config.onvif_enable ||
        app_config.record_enable || app_config.http_post_enable || app_config.stream_enable)
        HAL_ERROR("gm8126", "Only one H.264 RTSP stream is supported; disable audio, OSD, "
            "MJPEG/JPEG, PTZ/ONVIF, recording, HTTP post and other outputs.\n");
    if (app_config.night_mode_enable) {
        if (app_config.adc_device[0] || app_config.ir_sensor_pin != 999)
            HAL_ERROR("gm8126", "Switching between day and night by itself isn't supported yet; "
                "remove night_mode.adc_device and ir_sensor_pin.\n");
        HAL_WARNING("gm8126", "Night mode only drives the IR-cut filter and the IR LEDs, "
            "the picture stays in colour.\n");
    }
    if (!app_config.mp4_enable || !app_config.rtsp_enable ||
        app_config.mp4_codecH265 || app_config.mp4_width != GM8126_WIDTH ||
        app_config.mp4_height != GM8126_HEIGHT || app_config.mp4_fps != 30 ||
        app_config.mp4_profile != HAL_VIDPROFILE_BASELINE ||
        app_config.mp4_mode != HAL_VIDMODE_CBR ||
        app_config.mp4_bitrate < 32 || app_config.mp4_bitrate > 8000 ||
        !app_config.mp4_gop || app_config.mp4_gop > 255 ||
        app_config.mirror || app_config.flip)
        HAL_ERROR("gm8126", "Use H.264 Baseline/CBR, 1280x720 at native 30 fps, "
            "32..8000 kbit/s, GOP 1..255, and no mirror/flip.\n");
    return EXIT_SUCCESS;
}

int gm8126_control_cli(int argc, char **argv)
{
    static const struct option options[] = {
        {"gain", required_argument, NULL, 'g'},
        {"exposure", required_argument, NULL, 'e'},
        {NULL, 0, NULL, 0}
    };
    struct v4l2_ext_control values[2] = {0};
    struct v4l2_ext_controls controls = {.controls = values};
    int gain = -1, exposure = -1, option;
    while ((option = getopt_long(argc, argv, "", options, NULL)) != -1) {
        char *end;
        if (option != 'g' && option != 'e')
            HAL_ERROR("gm8126", "Usage: divinus [--gain INDEX] [--exposure LINES]\n");
        errno = 0;
        long value = strtol(optarg, &end, 10);
        if (errno || end == optarg || *end || value < 0 || value > INT_MAX)
            HAL_ERROR("gm8126", "Invalid manual control value: %s\n", optarg);
        if (option == 'g') gain = value;
        else exposure = value;
    }
    if (optind != argc || (gain < 0 && exposure < 0))
        HAL_ERROR("gm8126", "Usage: divinus [--gain INDEX] [--exposure LINES]\n");
    if (gain >= 0)
        values[controls.count++] = (struct v4l2_ext_control){
            .id = V4L2_CID_ANALOGUE_GAIN, .value = gain};
    if (exposure >= 0)
        values[controls.count++] = (struct v4l2_ext_control){
            .id = V4L2_CID_EXPOSURE, .value = exposure};
    int fd = gm8126_find_video("gm-cap020", "GM8126 capture");
    if (fd < 0)
        HAL_ERROR("gm8126", "Finding capture controls: %s\n", strerror(errno));
    int ret = gm8126_manual_controls(fd, exposure >= 0, gain >= 0);
    if (ret < 0)
        HAL_DANGER("gm8126", "Selecting manual controls: %s\n", strerror(errno));
    else ret = ioctl(fd, VIDIOC_S_EXT_CTRLS, &controls);
    if (ret < 0)
        HAL_DANGER("gm8126", "Setting manual controls (index %u): %s\n",
            controls.error_idx, strerror(errno));
    else {
        ret = ioctl(fd, VIDIOC_G_EXT_CTRLS, &controls);
        if (ret < 0)
            HAL_DANGER("gm8126", "Reading manual controls: %s\n", strerror(errno));
        else for (unsigned int i = 0; i < controls.count; i++)
            HAL_INFO("gm8126", "%s=%d\n",
                values[i].id == V4L2_CID_ANALOGUE_GAIN ? "analogue_gain" : "exposure",
                values[i].value);
    }
    if (close(fd) < 0) {
        HAL_DANGER("gm8126", "Closing control handle: %s\n", strerror(errno));
        ret = -1;
    }
    return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}

int gm8126_hal_init(void)
{
    memset(gm8126_state, 0, sizeof(gm8126_state));
    if (atexit(gm8126_cleanup))
        HAL_ERROR("gm8126", "Registering video cleanup failed.\n");
    return EXIT_SUCCESS;
}

int gm8126_video_create(char index, hal_vidconfig *config)
{
    if (index != 0 || config->codec != HAL_VIDCODEC_H264 ||
        config->width != GM8126_WIDTH || config->height != GM8126_HEIGHT ||
        config->framerate != 30 || config->profile != HAL_VIDPROFILE_BASELINE ||
        config->mode != HAL_VIDMODE_CBR)
        HAL_ERROR("gm8126", "Only channel 0, native 720p30 H.264 Baseline/CBR is supported.\n");
    if (gm8126_encoder_open(config) < 0)
        return EXIT_FAILURE;
    gm8126_state[0].payload = HAL_VIDCODEC_H264;
    return EXIT_SUCCESS;
}

void gm8126_video_request_idr(char index)
{
    if (index == 0)
        __atomic_store_n(&idr_requested, 1, __ATOMIC_RELAXED);
}

static int make_pack(const gm8126_frame *frame, hal_vidpack *pack)
{
    const unsigned char *data = frame->data;
    unsigned int sps = 0, pps = 0, idr = 0;
    memset(pack, 0, sizeof(*pack));
    pack->data = frame->data;
    pack->length = frame->length;
    pack->timestamp = frame->timestamp;
    for (size_t i = 0; i + 3 < frame->length;) {
        size_t start = i, prefix = 0;
        if (!data[i] && !data[i + 1]) {
            if (data[i + 2] == 1) prefix = 3;
            else if (i + 4 < frame->length && !data[i + 2] && data[i + 3] == 1)
                prefix = 4;
        }
        if (!prefix) { i++; continue; }
        if (pack->naluCnt == 8)
            HAL_ERROR("gm8126", "More than eight NAL units in an access unit.\n");
        if (pack->naluCnt)
            pack->nalu[pack->naluCnt - 1].length =
                start - pack->nalu[pack->naluCnt - 1].offset;
        int type = data[i + prefix] & 31;
        pack->nalu[pack->naluCnt++] = (hal_vidnalu){.offset = start, .type = type};
        sps |= type == 7;
        pps |= type == 8;
        idr |= type == 5;
        i += prefix + 1;
    }
    if (!pack->naluCnt || (idr && (!sps || !pps)))
        HAL_ERROR("gm8126", "Invalid Annex-B output or IDR without both SPS and PPS.\n");
    pack->nalu[pack->naluCnt - 1].length =
        frame->length - pack->nalu[pack->naluCnt - 1].offset;
    return EXIT_SUCCESS;
}

void *gm8126_video_thread(void)
{
    uint64_t first = 0, previous = 0;
    unsigned int frames = 0, previous_seq = 0, gaps = 0;
    int failed = 0;
    while (keepRunning) {
        gm8126_frame frame;
        if (__atomic_exchange_n(&idr_requested, 0, __ATOMIC_RELAXED) &&
            gm8126_force_keyframe() < 0) {
            HAL_DANGER("gm8126", "Requesting keyframe: %s\n", strerror(errno));
            failed = 1;
            break;
        }
        if (gm8126_encode(&frame) < 0) {
            failed = 1;
            break;
        }
        if (frames && (frame.timestamp <= previous)) {
            HAL_DANGER("gm8126", "Capture timestamp did not advance.\n");
            failed = 1;
            break;
        }
        if (frames && frame.sequence != previous_seq + 1) {
            gaps++;
            HAL_WARNING("gm8126", "Capture sequence gap: %u -> %u\n", previous_seq, frame.sequence);
        }
        previous = frame.timestamp;
        previous_seq = frame.sequence;
        if (!frames++) first = frame.timestamp;
        hal_vidpack pack;
        hal_vidstream stream = {.pack = &pack, .count = 1, .seq = frame.sequence};
        if (make_pack(&frame, &pack) || !gm8126_vid_cb ||
            gm8126_vid_cb(0, &stream) ||
            gm8126_encoded_release(frame.index) < 0) {
            HAL_DANGER("gm8126", "Delivering/recycling encoded output failed: %s\n", strerror(errno));
            failed = 1;
            break;
        }
        if (frames % 300 == 0)
            HAL_INFO("gm8126", "frames=%u capture_fps=%.6f sequence=%u gaps=%u\n",
                frames, (frames - 1) * 1000000.0 / (previous - first), previous_seq, gaps);
    }
    gm8126_cleanup();
    gm8126_failed = failed;
    keepRunning = 0;
    HAL_INFO("gm8126", "Video stopped after %u frames, %u sequence gaps.\n", frames, gaps);
    return NULL;
}
