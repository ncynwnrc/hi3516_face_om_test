#ifndef APP_CAMERA_H
#define APP_CAMERA_H

#include <signal.h>

#include "sample_comm.h"

typedef struct {
    sample_vi_cfg vi_cfg;
    sample_vpss_cfg vpss_cfg;
} app_camera_context;

void app_camera_init_context(app_camera_context *ctx);
td_s32 app_camera_start(app_camera_context *ctx);
void app_camera_stop(const app_camera_context *ctx);

td_s32 app_camera_start_motion_detect(void);
void app_camera_stop_motion_detect(void);

td_s32 app_camera_start_video_venc(void);
void app_camera_stop_video_venc(void);

td_s32 app_camera_run_detect_loop(const volatile sig_atomic_t *stop);
td_s32 app_camera_run_rtsp_server(td_u16 port, const volatile sig_atomic_t *stop);

#endif
