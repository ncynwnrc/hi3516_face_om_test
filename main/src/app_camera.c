#include "app_camera.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <unistd.h>

#include "app_register.h"
#ifndef APP_DISABLE_MOTION_DETECT
#include "app_motion.h"
#endif
#ifdef APP_USE_APP_DETECT_API
#include "app_detect.h"
#define app_detector_start app_detect_start
#define app_detector_stop app_detect_stop
#define app_detector_is_started app_detect_is_started
#define app_detector_get_input_size app_detect_get_input_size
#define app_detector_process_frame app_detect_process_frame
#else
#include "app_yolo.h"
#define app_detector_start app_yolo_start
#define app_detector_stop app_yolo_stop
#define app_detector_is_started app_yolo_is_started
#define app_detector_get_input_size app_yolo_get_input_size
#define app_detector_process_frame app_yolo_process_frame
#endif
#include "rtsp_demo.h"

#define APP_VENC_CHN 0
#define APP_VPSS_GRP 0
#define APP_VPSS_CHN OT_VPSS_CHN0
#define APP_MOTION_VPSS_CHN OT_VPSS_CHN1
#define APP_DETECT_VPSS_CHN OT_VPSS_CHN2
#define APP_SENSOR_WIDTH 2560
#define APP_SENSOR_HEIGHT 1440
#define APP_STREAM_WIDTH 640
#define APP_STREAM_HEIGHT 360
#define APP_STREAM_FPS 30
#define APP_STREAM_GOP 10
#define APP_MOTION_WIDTH 640
#define APP_MOTION_HEIGHT 360
#define APP_MOTION_FPS 5
#ifndef APP_DETECT_WIDTH
#define APP_DETECT_WIDTH 416
#endif
#ifndef APP_DETECT_HEIGHT
#define APP_DETECT_HEIGHT 416
#endif
#define APP_DETECT_FPS 5
#define APP_DETECT_MODEL_PATH "/data/model/det_hvf_normal.bin"
#define APP_RTSP_PATH "/live.h264"
#define APP_VENC_SEND_TIMEOUT_MS 40
#define APP_DETECT_FRAME_TIMEOUT_MS 10
#define APP_DETECT_COOLDOWN_FRAMES 4
#define APP_DETECT_RECT_HOLD_FRAMES 8
#define APP_FACE_KNOWN_COLOR 0x0000FF00
#define APP_FACE_UNKNOWN_COLOR 0x000000FF
#define APP_REGISTER_REQUEST_PATH "/tmp/face_register_request"
#define APP_RELOAD_REQUEST_PATH "/tmp/face_reload_request"

static pthread_t g_venc_feed_thread;
static td_bool g_venc_feed_started = TD_FALSE;
static td_bool g_venc_feed_stop = TD_FALSE;
static pthread_t g_detect_thread;
static td_bool g_detect_thread_started = TD_FALSE;
static td_bool g_detect_thread_stop = TD_FALSE;
static pthread_mutex_t g_detect_rect_mutex = PTHREAD_MUTEX_INITIALIZER;
static ot_sample_svp_rect_info g_detect_rect;

static void app_start_detector_if_compatible(void);

static int app_read_register_request(char *register_dir, size_t register_dir_size,
    char *feature_path, size_t feature_path_size)
{
    FILE *fp = fopen(APP_REGISTER_REQUEST_PATH, "r");
    char *nl;

    if (fp == TD_NULL) {
        return -1;
    }
    if (fgets(register_dir, (int)register_dir_size, fp) == TD_NULL ||
        fgets(feature_path, (int)feature_path_size, fp) == TD_NULL) {
        fclose(fp);
        return -1;
    }
    fclose(fp);
    nl = strchr(register_dir, '\n');
    if (nl != TD_NULL) {
        *nl = '\0';
    }
    nl = strchr(feature_path, '\n');
    if (nl != TD_NULL) {
        *nl = '\0';
    }
    return (register_dir[0] != '\0' && feature_path[0] != '\0') ? 0 : -1;
}

static void app_handle_register_request(void)
{
    char register_dir[160];
    char feature_path[160];

    if (app_read_register_request(register_dir, sizeof(register_dir), feature_path, sizeof(feature_path)) != 0) {
        (void)unlink(APP_REGISTER_REQUEST_PATH);
        return;
    }
    printf("register: request detected, dir=%s feature=%s\n", register_dir, feature_path);
    (void)unlink(APP_REGISTER_REQUEST_PATH);
    (void)pthread_mutex_lock(&g_detect_rect_mutex);
    (void)memset_s(&g_detect_rect, sizeof(g_detect_rect), 0, sizeof(g_detect_rect));
    (void)pthread_mutex_unlock(&g_detect_rect_mutex);
    app_detector_stop();
    (void)app_register_user_from_images(register_dir, feature_path);
    app_start_detector_if_compatible();
}

static void app_handle_reload_request(void)
{
    printf("face: reload request detected.\n");
    (void)unlink(APP_RELOAD_REQUEST_PATH);
    (void)pthread_mutex_lock(&g_detect_rect_mutex);
    (void)memset_s(&g_detect_rect, sizeof(g_detect_rect), 0, sizeof(g_detect_rect));
    (void)pthread_mutex_unlock(&g_detect_rect_mutex);
    app_detector_stop();
    app_start_detector_if_compatible();
}

void app_camera_init_context(app_camera_context *ctx)
{
    (void)memset_s(ctx, sizeof(*ctx), 0, sizeof(*ctx));
}

static void app_get_vpss_cfg(sample_vpss_cfg *vpss_cfg)
{
    sample_vpss_chn_attr vpss_chn_attr;
    ot_vpss_chn chn;

    (void)memset_s(vpss_cfg, sizeof(*vpss_cfg), 0, sizeof(*vpss_cfg));
    sample_comm_vpss_get_default_grp_attr(&vpss_cfg->grp_attr);
    sample_comm_vpss_get_default_3dnr_attr(&vpss_cfg->nr_attr);

    vpss_cfg->vpss_grp = APP_VPSS_GRP;
    vpss_cfg->grp_attr.max_width = APP_SENSOR_WIDTH;
    vpss_cfg->grp_attr.max_height = APP_SENSOR_HEIGHT;
    vpss_cfg->grp_attr.frame_rate.src_frame_rate = 30;
    vpss_cfg->grp_attr.frame_rate.dst_frame_rate = 30;

    for (chn = 0; chn < OT_VPSS_MAX_PHYS_CHN_NUM; chn++) {
        vpss_cfg->chn_en[chn] = TD_FALSE;
        sample_comm_vpss_get_default_chn_attr(&vpss_cfg->chn_attr[chn]);
        vpss_cfg->chn_attr[chn].compress_mode = OT_COMPRESS_MODE_NONE;
        vpss_cfg->chn_attr[chn].pixel_format = OT_PIXEL_FORMAT_YUV_SEMIPLANAR_420;
        vpss_cfg->chn_attr[chn].width = APP_STREAM_WIDTH;
        vpss_cfg->chn_attr[chn].height = APP_STREAM_HEIGHT;
        vpss_cfg->chn_attr[chn].frame_rate.src_frame_rate = 30;
        vpss_cfg->chn_attr[chn].frame_rate.dst_frame_rate = APP_STREAM_FPS;
        vpss_cfg->chn_attr[chn].depth = 1;
    }

    (void)memset_s(&vpss_chn_attr, sizeof(vpss_chn_attr), 0, sizeof(vpss_chn_attr));
    (void)vpss_chn_attr;
    vpss_cfg->chn_en[APP_VPSS_CHN] = TD_TRUE;
#ifndef APP_DISABLE_MOTION_DETECT
    vpss_cfg->chn_en[APP_MOTION_VPSS_CHN] = TD_TRUE;
    vpss_cfg->chn_attr[APP_MOTION_VPSS_CHN].width = APP_MOTION_WIDTH;
    vpss_cfg->chn_attr[APP_MOTION_VPSS_CHN].height = APP_MOTION_HEIGHT;
    vpss_cfg->chn_attr[APP_MOTION_VPSS_CHN].frame_rate.dst_frame_rate = APP_MOTION_FPS;
    vpss_cfg->chn_attr[APP_MOTION_VPSS_CHN].depth = 2;
#endif

    vpss_cfg->chn_en[APP_DETECT_VPSS_CHN] = TD_TRUE;
    vpss_cfg->chn_attr[APP_DETECT_VPSS_CHN].width = APP_DETECT_WIDTH;
    vpss_cfg->chn_attr[APP_DETECT_VPSS_CHN].height = APP_DETECT_HEIGHT;
    vpss_cfg->chn_attr[APP_DETECT_VPSS_CHN].frame_rate.dst_frame_rate = APP_DETECT_FPS;
    vpss_cfg->chn_attr[APP_DETECT_VPSS_CHN].depth = 2;
}

static td_s32 app_start_vpss(const sample_vpss_cfg *vpss_cfg)
{
    sample_vpss_chn_attr vpss_chn_attr = {0};

    (void)memcpy_s(&vpss_chn_attr.chn_attr[0], sizeof(ot_vpss_chn_attr) * OT_VPSS_MAX_PHYS_CHN_NUM,
        vpss_cfg->chn_attr, sizeof(ot_vpss_chn_attr) * OT_VPSS_MAX_PHYS_CHN_NUM);
    (void)memcpy_s(vpss_chn_attr.chn_enable, sizeof(vpss_chn_attr.chn_enable),
        vpss_cfg->chn_en, sizeof(vpss_cfg->chn_en));
    vpss_chn_attr.chn_array_size = OT_VPSS_MAX_PHYS_CHN_NUM;

    return sample_common_vpss_start(vpss_cfg->vpss_grp, &vpss_cfg->grp_attr, &vpss_chn_attr);
}

td_s32 app_camera_start(app_camera_context *ctx)
{
    td_s32 ret;
    ot_vb_cfg vb_cfg;
    sample_vb_param vb_param;

    (void)memset_s(&vb_param, sizeof(vb_param), 0, sizeof(vb_param));
    vb_param.vb_size[0].width = APP_SENSOR_WIDTH;
    vb_param.vb_size[0].height = APP_SENSOR_HEIGHT;
    vb_param.vb_size[1].width = APP_SENSOR_WIDTH;
    vb_param.vb_size[1].height = APP_SENSOR_HEIGHT;
    vb_param.vb_size[2].width = APP_STREAM_WIDTH;
    vb_param.vb_size[2].height = APP_STREAM_HEIGHT;
    vb_param.pixel_format[0] = OT_PIXEL_FORMAT_RGB_BAYER_12BPP;
    vb_param.pixel_format[1] = OT_PIXEL_FORMAT_YVU_SEMIPLANAR_420;
    vb_param.pixel_format[2] = OT_PIXEL_FORMAT_YUV_SEMIPLANAR_420;
    vb_param.compress_mode[0] = OT_COMPRESS_MODE_LINE;
    vb_param.compress_mode[1] = OT_COMPRESS_MODE_NONE;
    vb_param.compress_mode[2] = OT_COMPRESS_MODE_NONE;
    vb_param.video_format[0] = OT_VIDEO_FORMAT_LINEAR;
    vb_param.video_format[1] = OT_VIDEO_FORMAT_LINEAR;
    vb_param.video_format[2] = OT_VIDEO_FORMAT_LINEAR;
    vb_param.blk_num[0] = 6;
    vb_param.blk_num[1] = 4;
    vb_param.blk_num[2] = 12;

    sample_comm_sys_get_default_vb_cfg(&vb_param, &vb_cfg);
    ret = sample_comm_sys_init_with_vb_supplement(&vb_cfg,
        OT_VB_SUPPLEMENT_BNR_MOT_MASK | OT_VB_SUPPLEMENT_MOTION_DATA_MASK);
    if (ret != TD_SUCCESS) {
        printf("sample_comm_sys_init_with_vb_supplement failed: 0x%x\n", ret);
        printf("hint: load camera MPP kmods first, for example: cd /kmod && ./load_sc4336p.sh\n");
        return ret;
    }

    ret = sample_comm_vi_set_vi_vpss_mode(OT_VI_OFFLINE_VPSS_OFFLINE, OT_VI_AIISP_MODE_DEFAULT);
    if (ret != TD_SUCCESS) {
        printf("sample_comm_vi_set_vi_vpss_mode failed: 0x%x\n", ret);
        sample_comm_sys_exit();
        return ret;
    }

    sample_comm_vi_get_default_vi_cfg(SC4336P_MIPI_4M_30FPS_10BIT, &ctx->vi_cfg);
    ret = sample_comm_vi_start_vi(&ctx->vi_cfg);
    if (ret != TD_SUCCESS) {
        printf("sample_comm_vi_start_vi failed: 0x%x\n", ret);
        sample_comm_sys_exit();
        return ret;
    }

    app_get_vpss_cfg(&ctx->vpss_cfg);
    ret = app_start_vpss(&ctx->vpss_cfg);
    if (ret != TD_SUCCESS) {
        printf("sample_common_vpss_start failed: 0x%x\n", ret);
        sample_comm_vi_stop_vi(&ctx->vi_cfg);
        sample_comm_sys_exit();
        return ret;
    }

    ret = sample_comm_vi_bind_vpss(0, 0, APP_VPSS_GRP, 0);
    if (ret != TD_SUCCESS) {
        printf("sample_comm_vi_bind_vpss failed: 0x%x\n", ret);
        (void)sample_common_vpss_stop(APP_VPSS_GRP, ctx->vpss_cfg.chn_en, OT_VPSS_MAX_PHYS_CHN_NUM);
        sample_comm_vi_stop_vi(&ctx->vi_cfg);
        sample_comm_sys_exit();
        return ret;
    }

    return TD_SUCCESS;
}

void app_camera_stop(const app_camera_context *ctx)
{
    sample_comm_vi_un_bind_vpss(0, 0, APP_VPSS_GRP, 0);
    (void)sample_common_vpss_stop(APP_VPSS_GRP, ctx->vpss_cfg.chn_en, OT_VPSS_MAX_PHYS_CHN_NUM);
    sample_comm_vi_stop_vi(&ctx->vi_cfg);
    sample_comm_sys_exit();
}

td_s32 app_camera_start_motion_detect(void)
{
#ifdef APP_DISABLE_MOTION_DETECT
    printf("motion detection disabled at build time.\n");
    return TD_FAILURE;
#else
    return app_motion_start(APP_VPSS_GRP, APP_MOTION_VPSS_CHN, APP_MOTION_WIDTH, APP_MOTION_HEIGHT,
        APP_STREAM_WIDTH, APP_STREAM_HEIGHT);
#endif
}

void app_camera_stop_motion_detect(void)
{
#ifndef APP_DISABLE_MOTION_DETECT
    app_motion_stop();
#endif
}

static void app_get_venc_param(sample_comm_venc_chn_param *venc_param)
{
    (void)memset_s(venc_param, sizeof(*venc_param), 0, sizeof(*venc_param));
    venc_param->frame_rate = APP_STREAM_FPS;
    venc_param->stats_time = 1;
    venc_param->gop = APP_STREAM_GOP;
    venc_param->venc_size.width = APP_STREAM_WIDTH;
    venc_param->venc_size.height = APP_STREAM_HEIGHT;
    venc_param->size = sample_comm_sys_get_pic_enum(&venc_param->venc_size);
    venc_param->profile = 0;
    venc_param->is_rcn_ref_share_buf = TD_FALSE;
    venc_param->gop_attr.gop_mode = OT_VENC_GOP_MODE_NORMAL_P;
    venc_param->gop_attr.normal_p.ip_qp_delta = 2;
    venc_param->type = OT_PT_H264;
    venc_param->rc_mode = SAMPLE_RC_CBR;
}

static td_s32 app_draw_motion_rects(const ot_video_frame_info *frame_info, ot_sample_svp_rect_info *rect)
{
    ot_vgs_handle vgs_handle = -1;
    ot_vgs_task_attr vgs_task;
    ot_cover cover;
    td_s32 ret;
    td_u16 i;
    td_u16 added = 0;

    if (rect->num == 0) {
        return TD_SUCCESS;
    }

    ret = ss_mpi_vgs_begin_job(&vgs_handle);
    if (ret != TD_SUCCESS) {
        printf("ss_mpi_vgs_begin_job failed: 0x%x\n", ret);
        return ret;
    }

    ret = memcpy_s(&vgs_task.img_in, sizeof(vgs_task.img_in), frame_info, sizeof(*frame_info));
    if (ret != EOK) {
        ss_mpi_vgs_cancel_job(vgs_handle);
        return TD_FAILURE;
    }
    ret = memcpy_s(&vgs_task.img_out, sizeof(vgs_task.img_out), frame_info, sizeof(*frame_info));
    if (ret != EOK) {
        ss_mpi_vgs_cancel_job(vgs_handle);
        return TD_FAILURE;
    }

    (void)memset_s(&cover, sizeof(cover), 0, sizeof(cover));
    cover.type = OT_COVER_RECT;
    cover.rect_attr.is_solid = TD_FALSE;
    cover.rect_attr.thick = 2;

    for (i = 0; i < rect->num; i++) {
        cover.color = (rect->ids[i] == 1) ? APP_FACE_KNOWN_COLOR : APP_FACE_UNKNOWN_COLOR;
        cover.rect_attr.rect.x = rect->rect[i].point[0].x;
        cover.rect_attr.rect.y = rect->rect[i].point[0].y;
        cover.rect_attr.rect.width = (td_u32)(rect->rect[i].point[2].x - rect->rect[i].point[0].x);
        cover.rect_attr.rect.height = (td_u32)(rect->rect[i].point[2].y - rect->rect[i].point[0].y);
        if (cover.rect_attr.rect.width == 0 || cover.rect_attr.rect.height == 0) {
            continue;
        }

        ret = ss_mpi_vgs_add_cover_task(vgs_handle, &vgs_task, &cover, 1);
        if (ret != TD_SUCCESS) {
            printf("skip invalid motion rect: ret=0x%x rect=(%d,%d,%u,%u)\n", ret,
                cover.rect_attr.rect.x, cover.rect_attr.rect.y,
                cover.rect_attr.rect.width, cover.rect_attr.rect.height);
            continue;
        }
        added++;
    }

    if (added == 0) {
        ss_mpi_vgs_cancel_job(vgs_handle);
        return TD_SUCCESS;
    }

    ret = ss_mpi_vgs_end_job(vgs_handle);
    if (ret != TD_SUCCESS) {
        printf("ss_mpi_vgs_end_job failed: 0x%x\n", ret);
        ss_mpi_vgs_cancel_job(vgs_handle);
    }

    return ret;
}

static void *app_venc_feed_proc(void *arg)
{
    ot_video_frame_info frame;
    ot_sample_svp_rect_info rect;
    td_s32 ret;

    (void)arg;
    while (g_venc_feed_stop != TD_TRUE) {
        (void)memset_s(&frame, sizeof(frame), 0, sizeof(frame));
        ret = ss_mpi_vpss_get_chn_frame(APP_VPSS_GRP, APP_VPSS_CHN, &frame, APP_VENC_SEND_TIMEOUT_MS);
        if (ret != TD_SUCCESS) {
            if (g_venc_feed_stop != TD_TRUE) {
                usleep(20 * 1000);
            }
            continue;
        }

        (void)memset_s(&rect, sizeof(rect), 0, sizeof(rect));
        (void)pthread_mutex_lock(&g_detect_rect_mutex);
        rect = g_detect_rect;
        (void)pthread_mutex_unlock(&g_detect_rect_mutex);

        ret = app_draw_motion_rects(&frame, &rect);
        if (ret != TD_SUCCESS) {
            printf("draw motion rects failed: 0x%x\n", ret);
        }

        ret = ss_mpi_venc_send_frame(APP_VENC_CHN, &frame, APP_VENC_SEND_TIMEOUT_MS);
        if (ret != TD_SUCCESS && g_venc_feed_stop != TD_TRUE) {
            printf("ss_mpi_venc_send_frame failed: 0x%x\n", ret);
        }

        ret = ss_mpi_vpss_release_chn_frame(APP_VPSS_GRP, APP_VPSS_CHN, &frame);
        if (ret != TD_SUCCESS) {
            printf("ss_mpi_vpss_release_chn_frame failed: 0x%x\n", ret);
        }
    }

    return TD_NULL;
}

static void *app_detect_proc(void *arg)
{
    ot_video_frame_info detect_frame;
    ot_video_frame_info show_ref;
    ot_sample_svp_rect_info detect_rect;
    td_s32 ret;

    (void)arg;
    while (g_detect_thread_stop != TD_TRUE) {
        if (access(APP_REGISTER_REQUEST_PATH, F_OK) == 0) {
            app_handle_register_request();
        }
        if (access(APP_RELOAD_REQUEST_PATH, F_OK) == 0) {
            app_handle_reload_request();
        }
        if (app_detector_is_started() != TD_TRUE) {
            usleep(20 * 1000);
            continue;
        }

        (void)memset_s(&detect_frame, sizeof(detect_frame), 0, sizeof(detect_frame));
        ret = ss_mpi_vpss_get_chn_frame(APP_VPSS_GRP, APP_DETECT_VPSS_CHN, &detect_frame, APP_VENC_SEND_TIMEOUT_MS);
        if (ret != TD_SUCCESS) {
            if (g_detect_thread_stop != TD_TRUE) {
                usleep(20 * 1000);
            }
            continue;
        }

        show_ref = detect_frame;
        show_ref.video_frame.width = APP_STREAM_WIDTH;
        show_ref.video_frame.height = APP_STREAM_HEIGHT;
        (void)memset_s(&detect_rect, sizeof(detect_rect), 0, sizeof(detect_rect));
        ret = app_detector_process_frame(&detect_frame, &show_ref, &detect_rect);
        if (ret == TD_SUCCESS) {
            (void)pthread_mutex_lock(&g_detect_rect_mutex);
            g_detect_rect = detect_rect;
            (void)pthread_mutex_unlock(&g_detect_rect_mutex);
        } else {
            printf("detector process frame failed: 0x%x\n", ret);
        }

        ret = ss_mpi_vpss_release_chn_frame(APP_VPSS_GRP, APP_DETECT_VPSS_CHN, &detect_frame);
        if (ret != TD_SUCCESS) {
            printf("release detector frame failed: 0x%x\n", ret);
        }
    }

    return TD_NULL;
}

static td_s32 app_start_detect_thread(void)
{
    td_s32 ret;

    if (app_detector_is_started() != TD_TRUE) {
        return TD_SUCCESS;
    }
    (void)pthread_mutex_lock(&g_detect_rect_mutex);
    (void)memset_s(&g_detect_rect, sizeof(g_detect_rect), 0, sizeof(g_detect_rect));
    (void)pthread_mutex_unlock(&g_detect_rect_mutex);
    g_detect_thread_stop = TD_FALSE;
    ret = pthread_create(&g_detect_thread, TD_NULL, app_detect_proc, TD_NULL);
    if (ret != 0) {
        printf("detect pthread_create failed: %d\n", ret);
        return TD_FAILURE;
    }
    g_detect_thread_started = TD_TRUE;
    return TD_SUCCESS;
}

static void app_stop_detect_thread(void)
{
    if (g_detect_thread_started == TD_TRUE) {
        g_detect_thread_stop = TD_TRUE;
        (void)pthread_join(g_detect_thread, TD_NULL);
        g_detect_thread_started = TD_FALSE;
    }
}

static td_s32 app_start_venc_feed(void)
{
    td_s32 ret;

    g_venc_feed_stop = TD_FALSE;
    ret = pthread_create(&g_venc_feed_thread, TD_NULL, app_venc_feed_proc, TD_NULL);
    if (ret != 0) {
        printf("venc feed pthread_create failed: %d\n", ret);
        return TD_FAILURE;
    }

    g_venc_feed_started = TD_TRUE;
    return TD_SUCCESS;
}

static void app_stop_venc_feed(void)
{
    if (g_venc_feed_started == TD_TRUE) {
        g_venc_feed_stop = TD_TRUE;
        (void)pthread_join(g_venc_feed_thread, TD_NULL);
        g_venc_feed_started = TD_FALSE;
    }
}

static void app_start_detector_if_compatible(void)
{
    td_s32 ret;
    ot_size detect_size = {0};

    ret = app_detector_start(APP_DETECT_MODEL_PATH);
    if (ret != TD_SUCCESS) {
        printf("detector disabled because startup failed: 0x%x\n", ret);
        return;
    }

    ret = app_detector_get_input_size(&detect_size);
    if (ret != TD_SUCCESS || detect_size.width != APP_DETECT_WIDTH || detect_size.height != APP_DETECT_HEIGHT) {
        printf("detector disabled: model input %ux%u does not match VPSS chn%d %ux%u\n",
            detect_size.width, detect_size.height, APP_DETECT_VPSS_CHN, APP_DETECT_WIDTH, APP_DETECT_HEIGHT);
        app_detector_stop();
    }
}

td_s32 app_camera_start_video_venc(void)
{
    td_s32 ret;
    sample_comm_venc_chn_param venc_param;

    app_start_detector_if_compatible();

    app_get_venc_param(&venc_param);
    ret = sample_comm_venc_start(APP_VENC_CHN, &venc_param);
    if (ret != TD_SUCCESS) {
        printf("sample_comm_venc_start failed: 0x%x\n", ret);
        printf("hint: VENC channel create failed; falling back to console-only detection.\n");
        return ret;
    }

    ret = app_start_venc_feed();
    if (ret != TD_SUCCESS) {
        (void)sample_comm_venc_stop(APP_VENC_CHN);
        return ret;
    }

    ret = app_start_detect_thread();
    if (ret != TD_SUCCESS) {
        app_stop_venc_feed();
        (void)sample_comm_venc_stop(APP_VENC_CHN);
        return ret;
    }

    return TD_SUCCESS;
}

void app_camera_stop_video_venc(void)
{
    app_stop_detect_thread();
    app_stop_venc_feed();
    app_detector_stop();
    (void)sample_comm_venc_stop(APP_VENC_CHN);
}

td_s32 app_camera_run_detect_loop(const volatile sig_atomic_t *stop)
{
    ot_video_frame_info detect_frame;
    ot_sample_svp_rect_info detect_rect;
    td_s32 ret;

    if (app_detector_is_started() != TD_TRUE) {
        app_start_detector_if_compatible();
    }
    if (app_detector_is_started() != TD_TRUE) {
        return TD_FAILURE;
    }

    printf("console detection loop started; press Ctrl+C to stop.\n");
    while (!*stop) {
        if (access(APP_REGISTER_REQUEST_PATH, F_OK) == 0) {
            app_handle_register_request();
            if (app_detector_is_started() != TD_TRUE) {
                return TD_FAILURE;
            }
        }
        if (access(APP_RELOAD_REQUEST_PATH, F_OK) == 0) {
            app_handle_reload_request();
            if (app_detector_is_started() != TD_TRUE) {
                return TD_FAILURE;
            }
        }
        (void)memset_s(&detect_frame, sizeof(detect_frame), 0, sizeof(detect_frame));
        ret = ss_mpi_vpss_get_chn_frame(APP_VPSS_GRP, APP_DETECT_VPSS_CHN, &detect_frame,
            APP_VENC_SEND_TIMEOUT_MS);
        if (ret != TD_SUCCESS) {
            usleep(20 * 1000);
            continue;
        }

        (void)memset_s(&detect_rect, sizeof(detect_rect), 0, sizeof(detect_rect));
        (void)app_detector_process_frame(&detect_frame, &detect_frame, &detect_rect);
        ret = ss_mpi_vpss_release_chn_frame(APP_VPSS_GRP, APP_DETECT_VPSS_CHN, &detect_frame);
        if (ret != TD_SUCCESS) {
            printf("release detector frame failed: 0x%x\n", ret);
        }
    }

    app_detector_stop();
    return TD_SUCCESS;
}

static td_s32 app_send_venc_stream_to_rtsp(rtsp_demo_handle rtsp_demo, rtsp_session_handle session,
    ot_venc_stream *stream)
{
    td_u32 i;

    for (i = 0; i < stream->pack_cnt; i++) {
        const td_u8 *data = stream->pack[i].addr + stream->pack[i].offset;
        td_u32 len = stream->pack[i].len - stream->pack[i].offset;

        if (stream->pack[i].data_type.h264_type == OT_VENC_H264_NALU_SEI) {
            continue;
        }

        if (rtsp_sever_tx_video(rtsp_demo, session, data, (int)len, stream->pack[i].pts) < 0) {
            printf("rtsp_sever_tx_video failed\n");
            return TD_FAILURE;
        }
    }

    return TD_SUCCESS;
}

static td_s32 app_stream_to_rtsp(rtsp_demo_handle rtsp_demo, rtsp_session_handle session,
    const volatile sig_atomic_t *stop)
{
    fd_set read_fds;
    struct timeval timeout_val;
    ot_venc_chn_status stat;
    ot_venc_stream stream;
    td_s32 venc_fd;
    td_s32 ret;

    venc_fd = ss_mpi_venc_get_fd(APP_VENC_CHN);
    if (venc_fd < 0) {
        printf("ss_mpi_venc_get_fd failed: %d\n", venc_fd);
        return TD_FAILURE;
    }

    (void)ss_mpi_venc_request_idr(APP_VENC_CHN, TD_TRUE);

    while (!*stop) {
        (void)rtsp_do_event(rtsp_demo);

        FD_ZERO(&read_fds);
        FD_SET(venc_fd, &read_fds);
        timeout_val.tv_sec = 0;
        timeout_val.tv_usec = 5000;

        ret = select(venc_fd + 1, &read_fds, TD_NULL, TD_NULL, &timeout_val);
        if (ret < 0) {
            if (errno == EINTR) {
                continue;
            }
            printf("wait video stream failed: ret=%d errno=%d\n", ret, errno);
            return TD_FAILURE;
        }

        if (ret == 0 || !FD_ISSET(venc_fd, &read_fds)) {
            continue;
        }

        ret = ss_mpi_venc_query_status(APP_VENC_CHN, &stat);
        if (ret != TD_SUCCESS || stat.cur_packs == 0) {
            printf("ss_mpi_venc_query_status failed or empty: ret=0x%x packs=%u\n", ret, stat.cur_packs);
            return TD_FAILURE;
        }

        (void)memset_s(&stream, sizeof(stream), 0, sizeof(stream));
        stream.pack = (ot_venc_pack *)malloc(sizeof(ot_venc_pack) * stat.cur_packs);
        if (stream.pack == TD_NULL) {
            printf("malloc venc packs failed\n");
            return TD_FAILURE;
        }

        stream.pack_cnt = stat.cur_packs;
        ret = ss_mpi_venc_get_stream(APP_VENC_CHN, &stream, TD_TRUE);
        if (ret != TD_SUCCESS) {
            printf("ss_mpi_venc_get_stream failed: 0x%x\n", ret);
            free(stream.pack);
            return ret;
        }

        ret = app_send_venc_stream_to_rtsp(rtsp_demo, session, &stream);
        (void)ss_mpi_venc_release_stream(APP_VENC_CHN, &stream);
        free(stream.pack);
        if (ret != TD_SUCCESS) {
            return ret;
        }
    }

    return TD_SUCCESS;
}

td_s32 app_camera_run_rtsp_server(td_u16 port, const volatile sig_atomic_t *stop)
{
    rtsp_demo_handle rtsp_demo;
    rtsp_session_handle session;
    td_s32 ret;

    g_rtsp_enable = 1;
    rtsp_demo = create_rtsp_demo(port);
    if (rtsp_demo == TD_NULL) {
        printf("create_rtsp_demo failed on port %u\n", port);
        return TD_FAILURE;
    }

    session = create_rtsp_session(rtsp_demo, RTSP_CODEC_ID_VIDEO_H264, APP_RTSP_PATH);
    if (session == TD_NULL) {
        printf("create_rtsp_session failed\n");
        rtsp_del_demo(rtsp_demo);
        g_rtsp_enable = 0;
        return TD_FAILURE;
    }

    printf("RTSP stream ready: rtsp://<board-ip>:%u%s\n", port, APP_RTSP_PATH);
    ret = app_stream_to_rtsp(rtsp_demo, session, stop);

    rtsp_del_session(session);
    rtsp_del_demo(rtsp_demo);
    g_rtsp_enable = 0;
    return *stop ? TD_SUCCESS : ret;
}
