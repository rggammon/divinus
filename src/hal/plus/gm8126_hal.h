#pragma once

#include "gm8126_v4l2.h"

extern hal_chnstate gm8126_state[1];
extern int (*gm8126_vid_cb)(char, hal_vidstream *);
extern int gm8126_failed;

int gm8126_system_identify(void);
int gm8126_config_validate(void);
int gm8126_control_cli(int argc, char **argv);
int gm8126_hal_init(void);
int gm8126_video_create(char index, hal_vidconfig *config);
void gm8126_video_request_idr(char index);
void *gm8126_video_thread(void);
