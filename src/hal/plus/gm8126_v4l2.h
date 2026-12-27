#pragma once

#include "../types.h"
#include <stddef.h>
#include <stdint.h>

#define GM8126_WIDTH 1280
#define GM8126_HEIGHT 720
#define GM8126_RAW_SIZE (GM8126_WIDTH * GM8126_HEIGHT * 2)

typedef struct {
    void *data;
    size_t length;
    uint64_t timestamp;
    unsigned int sequence;
    unsigned int flags;
    unsigned int index;
} gm8126_frame;

int gm8126_compatible(const char *data, size_t length);
int gm8126_find_video(const char *driver, const char *card);
int gm8126_manual_controls(int fd, int exposure, int gain);
int gm8126_capture_open(void);
int gm8126_encoder_open(const hal_vidconfig *config);
int gm8126_stream_start(void);
int gm8126_encode(gm8126_frame *frame);
int gm8126_encoded_release(unsigned int index);
int gm8126_force_keyframe(void);
void gm8126_cleanup(void);
