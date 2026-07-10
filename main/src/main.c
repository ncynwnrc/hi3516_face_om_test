#include <signal.h>
#include <stdio.h>

#include "app_camera.h"
#include "app_portal.h"
#include "global_build_info_time.h"
#include "global_build_info_version.h"
#include "sample_comm.h"

#define APP_RTSP_PORT 8554

static volatile sig_atomic_t g_stop = 0;

static void app_handle_signal(int signo)
{
    if (signo == SIGINT || signo == SIGTERM) {
        g_stop = 1;
    }
}

int main(void)
{
    td_s32 ret;
    app_camera_context camera;

    sample_sys_signal(app_handle_signal);
    signal(SIGPIPE, SIG_IGN);

    printf("hi3516 face om camera detector\n");
    printf("build: %04d-%02d-%02d %02d:%02d:%02d, version %d.%d.%d-dev%d\n",
        BUILD_TIME_YEAR, BUILD_TIME_MONTH, BUILD_TIME_DAY,
        BUILD_TIME_HOUR, BUILD_TIME_MINUTE, BUILD_TIME_SECOND,
        BUILD_VERSION_MAJOR, BUILD_VERSION_MINOR, BUILD_VERSION_MICRO, BUILD_VERSION_DEV);

    if (app_portal_start() != TD_SUCCESS) {
        printf("[portal] start failed, continue without AP portal.\n");
    }

    app_camera_init_context(&camera);
    ret = app_camera_start(&camera);
    if (ret != TD_SUCCESS) {
        app_portal_stop();
        return ret;
    }

    ret = app_camera_start_video_venc();
    if (ret == TD_SUCCESS) {
        ret = app_camera_run_rtsp_server(APP_RTSP_PORT, &g_stop);
        app_camera_stop_video_venc();
    } else {
        printf("RTSP/VENC unavailable, running camera OM detection without video stream.\n");
        ret = app_camera_run_detect_loop(&g_stop);
    }

    app_camera_stop(&camera);
    app_portal_stop();
    return ret == TD_SUCCESS ? 0 : ret;
}
