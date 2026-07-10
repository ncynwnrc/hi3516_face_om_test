#include "app_servo.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define APP_SERVO_PWM_CHIP 3
#define APP_SERVO_PERIOD_NS 20000000
#define APP_SERVO_ANGLE_SCALE 10

#define APP_SERVO_TILT_CHANNEL 4
#define APP_SERVO_TILT_MIN_ANGLE (0 * APP_SERVO_ANGLE_SCALE)
#define APP_SERVO_TILT_MAX_ANGLE (180 * APP_SERVO_ANGLE_SCALE)
#define APP_SERVO_TILT_DEFAULT_ANGLE (50 * APP_SERVO_ANGLE_SCALE)
#define APP_SERVO_TILT_MIN_DUTY_NS 500000
#define APP_SERVO_TILT_MAX_DUTY_NS 2500000

#define APP_SERVO_PAN_CHANNEL 5
#define APP_SERVO_PAN_MIN_ANGLE (0 * APP_SERVO_ANGLE_SCALE)
#define APP_SERVO_PAN_MAX_ANGLE (180 * APP_SERVO_ANGLE_SCALE)
#define APP_SERVO_PAN_DEFAULT_ANGLE (90 * APP_SERVO_ANGLE_SCALE)
#define APP_SERVO_PAN_MIN_DUTY_NS 500000
#define APP_SERVO_PAN_MAX_DUTY_NS 2500000

#define APP_SERVO_PAN_DEADBAND_DIV 12
#define APP_SERVO_TILT_DEADBAND_DIV 12
#define APP_SERVO_STEP_DIV 80
#define APP_SERVO_MAX_STEP (5 * APP_SERVO_ANGLE_SCALE)
#define APP_SERVO_OUTPUT_MAX_STEP 5
#define APP_SERVO_TRACK_INTERVAL_MS 50
#define APP_SERVO_LOOP_INTERVAL_MS 5
#define APP_SERVO_PAN_OUTPUT_INTERVAL_MS 15
#define APP_SERVO_TILT_OUTPUT_INTERVAL_MS 15
#define APP_SERVO_FILTER_NUM 2
#define APP_SERVO_FILTER_DEN 3
#define APP_SERVO_PAN_REVERSE_CONFIRM 2
#define APP_SERVO_TILT_REVERSE_CONFIRM 2
#define APP_SERVO_PAN_SAME_DIR_CONFIRM 1
#define APP_SERVO_PAN_SETTLE_MS 60
#define APP_SERVO_OUTPUT_LOG_DIV 10

typedef struct {
    const char *name;
    unsigned int channel;
    int min_angle;
    int max_angle;
    int angle;
    int target_angle;
    unsigned int min_duty_ns;
    unsigned int max_duty_ns;
    td_bool configured;
} app_servo_axis;

typedef struct {
    const char *name;
    const char *cmd;
} app_servo_pinmux;

static const app_servo_pinmux g_pinmux[] = {
    { "PWM1_OUT4", "bspmm 0x10260038 0x1105" },
    { "PWM1_OUT5", "bspmm 0x1026003c 0x1105" },
};

static app_servo_axis g_tilt = {
    "tilt", APP_SERVO_TILT_CHANNEL, APP_SERVO_TILT_MIN_ANGLE, APP_SERVO_TILT_MAX_ANGLE,
    APP_SERVO_TILT_DEFAULT_ANGLE, APP_SERVO_TILT_DEFAULT_ANGLE,
    APP_SERVO_TILT_MIN_DUTY_NS, APP_SERVO_TILT_MAX_DUTY_NS,
};

static app_servo_axis g_pan = {
    "pan", APP_SERVO_PAN_CHANNEL, APP_SERVO_PAN_MIN_ANGLE, APP_SERVO_PAN_MAX_ANGLE,
    APP_SERVO_PAN_DEFAULT_ANGLE, APP_SERVO_PAN_DEFAULT_ANGLE,
    APP_SERVO_PAN_MIN_DUTY_NS, APP_SERVO_PAN_MAX_DUTY_NS,
};

static td_bool g_started = TD_FALSE;
static td_bool g_filter_valid = TD_FALSE;
static td_s32 g_filter_cx = 0;
static td_s32 g_filter_cy = 0;
static td_u64 g_last_track_ms = 0;
static int g_last_pan_step = 0;
static int g_last_tilt_step = 0;
static unsigned int g_pan_reverse_count = 0;
static unsigned int g_tilt_reverse_count = 0;
static int g_pending_pan_step = 0;
static unsigned int g_pan_same_dir_count = 0;
static td_u64 g_last_pan_target_ms = 0;
static pthread_t g_servo_thread;
static pthread_mutex_t g_servo_lock = PTHREAD_MUTEX_INITIALIZER;
static td_bool g_servo_thread_started = TD_FALSE;
static td_bool g_servo_thread_stop = TD_FALSE;

static td_bool app_servo_path_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? TD_TRUE : TD_FALSE;
}

static td_s32 app_servo_write_text(const char *path, const char *text)
{
    FILE *fp = fopen(path, "w");

    if (fp == TD_NULL) {
        printf("servo: open %s failed: %s\n", path, strerror(errno));
        return TD_FAILURE;
    }
    if (fprintf(fp, "%s", text) < 0) {
        printf("servo: write %s failed: %s\n", path, strerror(errno));
        fclose(fp);
        return TD_FAILURE;
    }
    if (fclose(fp) != 0 && errno != EINVAL) {
        printf("servo: close %s failed: %s\n", path, strerror(errno));
        return TD_FAILURE;
    }
    return TD_SUCCESS;
}

static td_s32 app_servo_write_u32(const char *path, unsigned int value)
{
    char buf[32];

    snprintf(buf, sizeof(buf), "%u", value);
    return app_servo_write_text(path, buf);
}

static void app_servo_make_paths(unsigned int channel, char *chip_path, size_t chip_size,
    char *channel_path, size_t channel_size)
{
    snprintf(chip_path, chip_size, "/sys/class/pwm/pwmchip%d", APP_SERVO_PWM_CHIP);
    snprintf(channel_path, channel_size, "%s/pwm%u", chip_path, channel);
}

static int app_servo_clamp(const app_servo_axis *axis, int angle)
{
    if (angle < axis->min_angle) {
        return axis->min_angle;
    }
    if (angle > axis->max_angle) {
        return axis->max_angle;
    }
    return angle;
}

static unsigned int app_servo_angle_to_duty(const app_servo_axis *axis, int angle)
{
    angle = app_servo_clamp(axis, angle);
    return axis->min_duty_ns + (unsigned int)((axis->max_duty_ns - axis->min_duty_ns) *
        (angle - axis->min_angle) / (axis->max_angle - axis->min_angle));
}

static td_s32 app_servo_export_if_needed(const app_servo_axis *axis, const char *chip_path,
    const char *channel_path)
{
    char export_path[128];

    if (app_servo_path_exists(chip_path) != TD_TRUE) {
        printf("servo: %s not found, check PWM driver and device tree\n", chip_path);
        return TD_FAILURE;
    }
    if (app_servo_path_exists(channel_path) == TD_TRUE) {
        return TD_SUCCESS;
    }

    snprintf(export_path, sizeof(export_path), "%s/export", chip_path);
    if (app_servo_write_u32(export_path, axis->channel) != TD_SUCCESS) {
        return TD_FAILURE;
    }

    for (int i = 0; i < 20; i++) {
        if (app_servo_path_exists(channel_path) == TD_TRUE) {
            return TD_SUCCESS;
        }
        usleep(10000);
    }

    printf("servo: %s was not created after export\n", channel_path);
    return TD_FAILURE;
}

static td_s32 app_servo_apply_with_log(app_servo_axis *axis, td_bool log_enable)
{
    char chip_path[128];
    char channel_path[128];
    char path[160];
    unsigned int duty_ns = app_servo_angle_to_duty(axis, axis->angle);

    app_servo_make_paths(axis->channel, chip_path, sizeof(chip_path), channel_path, sizeof(channel_path));
    if (app_servo_export_if_needed(axis, chip_path, channel_path) != TD_SUCCESS) {
        return TD_FAILURE;
    }

    if (axis->configured != TD_TRUE) {
        snprintf(path, sizeof(path), "%s/enable", channel_path);
        (void)app_servo_write_u32(path, 0);

        snprintf(path, sizeof(path), "%s/polarity", channel_path);
        (void)app_servo_write_text(path, "normal");

        snprintf(path, sizeof(path), "%s/period", channel_path);
        if (app_servo_write_u32(path, APP_SERVO_PERIOD_NS) != TD_SUCCESS) {
            return TD_FAILURE;
        }
    }

    snprintf(path, sizeof(path), "%s/duty_cycle", channel_path);
    if (app_servo_write_u32(path, duty_ns) != TD_SUCCESS) {
        return TD_FAILURE;
    }

    if (axis->configured != TD_TRUE) {
        snprintf(path, sizeof(path), "%s/enable", channel_path);
        if (app_servo_write_u32(path, 1) != TD_SUCCESS) {
            return TD_FAILURE;
        }
        axis->configured = TD_TRUE;
    }

    if (log_enable == TD_TRUE) {
        printf("servo: %s pwm%u angle=%d.%d duty=%u\n", axis->name, axis->channel,
            axis->angle / APP_SERVO_ANGLE_SCALE, abs(axis->angle % APP_SERVO_ANGLE_SCALE), duty_ns);
    }
    return TD_SUCCESS;
}

static td_s32 app_servo_apply(app_servo_axis *axis)
{
    return app_servo_apply_with_log(axis, TD_TRUE);
}

static td_u64 app_servo_now_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (td_u64)ts.tv_sec * 1000 + (td_u64)ts.tv_nsec / 1000000;
}

static td_s32 app_servo_configure_pinmux(void)
{
    for (size_t i = 0; i < sizeof(g_pinmux) / sizeof(g_pinmux[0]); i++) {
        int ret = system(g_pinmux[i].cmd);

        if (ret != 0) {
            printf("servo: configure %s pinmux failed: %s ret=%d\n", g_pinmux[i].name, g_pinmux[i].cmd, ret);
            return TD_FAILURE;
        }
    }
    return TD_SUCCESS;
}

static int app_servo_calc_step(td_s32 error, td_u32 deadband)
{
    int abs_error;
    int step;

    abs_error = error < 0 ? -error : error;
    if ((td_u32)abs_error <= deadband) {
        return 0;
    }

    step = ((abs_error - (int)deadband) * APP_SERVO_ANGLE_SCALE) / APP_SERVO_STEP_DIV +
        APP_SERVO_ANGLE_SCALE;
    if (step > APP_SERVO_MAX_STEP) {
        step = APP_SERVO_MAX_STEP;
    }
    return error > 0 ? step : -step;
}

static int app_servo_stabilize_step(int step, int *last_step, unsigned int *reverse_count,
    unsigned int reverse_confirm)
{
    if (step == 0) {
        *reverse_count = 0;
        return 0;
    }

    if (*last_step != 0 && ((step > 0) != (*last_step > 0))) {
        (*reverse_count)++;
        if (*reverse_count < reverse_confirm) {
            return 0;
        }
    }
    *reverse_count = 0;
    *last_step = step;
    return step;
}

static int app_servo_confirm_pan_step(int step)
{
    if (step == 0) {
        g_pending_pan_step = 0;
        g_pan_same_dir_count = 0;
        return 0;
    }

    if (step != g_pending_pan_step) {
        g_pending_pan_step = step;
        g_pan_same_dir_count = 1;
        return 0;
    }

    g_pan_same_dir_count++;
    if (g_pan_same_dir_count < APP_SERVO_PAN_SAME_DIR_CONFIRM) {
        return 0;
    }
    return step;
}

static int app_servo_step_toward(int current, int target, int max_step)
{
    int delta = target - current;

    if (delta > max_step) {
        return current + max_step;
    }
    if (delta < -max_step) {
        return current - max_step;
    }
    if (current < target) {
        return target;
    }
    if (current > target) {
        return target;
    }
    return current;
}

static void *app_servo_output_proc(void *arg)
{
    td_u64 last_pan_output_ms = 0;
    td_u64 last_tilt_output_ms = 0;
    td_u32 output_log_count = 0;

    (void)arg;

    while (g_servo_thread_stop != TD_TRUE) {
        td_u64 now_ms = app_servo_now_ms();
        td_bool pan_changed = TD_FALSE;
        td_bool tilt_changed = TD_FALSE;
        int pan_angle;
        int tilt_angle;
        int pan_target;
        int tilt_target;

        pthread_mutex_lock(&g_servo_lock);
        pan_angle = g_pan.angle;
        tilt_angle = g_tilt.angle;
        if (now_ms - last_pan_output_ms >= APP_SERVO_PAN_OUTPUT_INTERVAL_MS) {
            pan_angle = app_servo_step_toward(g_pan.angle, g_pan.target_angle, APP_SERVO_OUTPUT_MAX_STEP);
            last_pan_output_ms = now_ms;
        }
        if (now_ms - last_tilt_output_ms >= APP_SERVO_TILT_OUTPUT_INTERVAL_MS) {
            tilt_angle = app_servo_step_toward(g_tilt.angle, g_tilt.target_angle, APP_SERVO_OUTPUT_MAX_STEP);
            last_tilt_output_ms = now_ms;
        }
        if (pan_angle != g_pan.angle) {
            g_pan.angle = pan_angle;
            pan_changed = TD_TRUE;
        }
        if (tilt_angle != g_tilt.angle) {
            g_tilt.angle = tilt_angle;
            tilt_changed = TD_TRUE;
        }
        pan_target = g_pan.target_angle;
        tilt_target = g_tilt.target_angle;
        pthread_mutex_unlock(&g_servo_lock);

        if (pan_changed == TD_TRUE) {
            (void)app_servo_apply_with_log(&g_pan, TD_FALSE);
        }
        if (tilt_changed == TD_TRUE) {
            (void)app_servo_apply_with_log(&g_tilt, TD_FALSE);
        }
        if (pan_changed == TD_TRUE || tilt_changed == TD_TRUE) {
            output_log_count++;
        }
        if ((pan_changed == TD_TRUE || tilt_changed == TD_TRUE) && output_log_count >= APP_SERVO_OUTPUT_LOG_DIV) {
            printf("servo: output pan=%d.%d/%d.%d tilt=%d.%d/%d.%d\n",
                g_pan.angle / APP_SERVO_ANGLE_SCALE, abs(g_pan.angle % APP_SERVO_ANGLE_SCALE),
                pan_target / APP_SERVO_ANGLE_SCALE, abs(pan_target % APP_SERVO_ANGLE_SCALE),
                g_tilt.angle / APP_SERVO_ANGLE_SCALE, abs(g_tilt.angle % APP_SERVO_ANGLE_SCALE),
                tilt_target / APP_SERVO_ANGLE_SCALE, abs(tilt_target % APP_SERVO_ANGLE_SCALE));
            output_log_count = 0;
        }

        usleep(APP_SERVO_LOOP_INTERVAL_MS * 1000);
    }

    return TD_NULL;
}

td_s32 app_servo_start(void)
{
    if (g_started == TD_TRUE) {
        return TD_SUCCESS;
    }

    if (app_servo_configure_pinmux() != TD_SUCCESS) {
        return TD_FAILURE;
    }

    g_tilt.angle = APP_SERVO_TILT_DEFAULT_ANGLE;
    g_pan.angle = APP_SERVO_PAN_DEFAULT_ANGLE;
    g_tilt.target_angle = g_tilt.angle;
    g_pan.target_angle = g_pan.angle;
    g_tilt.configured = TD_FALSE;
    g_pan.configured = TD_FALSE;
    g_filter_valid = TD_FALSE;
    g_last_track_ms = 0;
    g_last_pan_step = 0;
    g_last_tilt_step = 0;
    g_pan_reverse_count = 0;
    g_tilt_reverse_count = 0;
    g_pending_pan_step = 0;
    g_pan_same_dir_count = 0;
    g_last_pan_target_ms = 0;
    if (app_servo_apply(&g_tilt) != TD_SUCCESS || app_servo_apply(&g_pan) != TD_SUCCESS) {
        return TD_FAILURE;
    }

    g_servo_thread_stop = TD_FALSE;
    if (pthread_create(&g_servo_thread, TD_NULL, app_servo_output_proc, TD_NULL) != 0) {
        printf("servo: output thread create failed\n");
        return TD_FAILURE;
    }
    g_servo_thread_started = TD_TRUE;

    g_started = TD_TRUE;
    return TD_SUCCESS;
}

void app_servo_stop(void)
{
    if (g_servo_thread_started == TD_TRUE) {
        g_servo_thread_stop = TD_TRUE;
        (void)pthread_join(g_servo_thread, TD_NULL);
        g_servo_thread_started = TD_FALSE;
    }
    g_started = TD_FALSE;
}

void app_servo_track_face(td_bool valid, td_u32 cx, td_u32 cy, td_u32 frame_width, td_u32 frame_height)
{
    td_s32 err_x;
    td_s32 err_y;
    int pan_step;
    int tilt_step;
    int next_pan_target;
    int next_tilt_target;
    td_u64 now_ms;

    if (g_started != TD_TRUE || valid != TD_TRUE || frame_width == 0 || frame_height == 0) {
        g_filter_valid = TD_FALSE;
        g_last_pan_step = 0;
        g_last_tilt_step = 0;
        g_pan_reverse_count = 0;
        g_tilt_reverse_count = 0;
        g_pending_pan_step = 0;
        g_pan_same_dir_count = 0;
        g_last_pan_target_ms = 0;
        return;
    }

    now_ms = app_servo_now_ms();
    if (g_last_track_ms != 0 && now_ms - g_last_track_ms < APP_SERVO_TRACK_INTERVAL_MS) {
        return;
    }
    g_last_track_ms = now_ms;

    if (g_filter_valid != TD_TRUE) {
        g_filter_cx = (td_s32)cx;
        g_filter_cy = (td_s32)cy;
        g_filter_valid = TD_TRUE;
    } else {
        g_filter_cx = (g_filter_cx * APP_SERVO_FILTER_NUM + (td_s32)cx) / APP_SERVO_FILTER_DEN;
        g_filter_cy = (g_filter_cy * APP_SERVO_FILTER_NUM + (td_s32)cy) / APP_SERVO_FILTER_DEN;
    }

    err_x = (td_s32)(frame_width / 2) - g_filter_cx;
    err_y = g_filter_cy - (td_s32)(frame_height / 2);
    pan_step = app_servo_calc_step(err_x, frame_width / APP_SERVO_PAN_DEADBAND_DIV);
    tilt_step = app_servo_calc_step(err_y, frame_height / APP_SERVO_TILT_DEADBAND_DIV);
    pan_step = app_servo_stabilize_step(pan_step, &g_last_pan_step, &g_pan_reverse_count,
        APP_SERVO_PAN_REVERSE_CONFIRM);
    pan_step = app_servo_confirm_pan_step(pan_step);
    if (pan_step != 0 && g_last_pan_target_ms != 0 && now_ms - g_last_pan_target_ms < APP_SERVO_PAN_SETTLE_MS) {
        pan_step = 0;
    }
    tilt_step = app_servo_stabilize_step(tilt_step, &g_last_tilt_step, &g_tilt_reverse_count,
        APP_SERVO_TILT_REVERSE_CONFIRM);

    if (pan_step != 0 || tilt_step != 0) {
        pthread_mutex_lock(&g_servo_lock);
        next_pan_target = app_servo_clamp(&g_pan, g_pan.target_angle + pan_step);
        next_tilt_target = app_servo_clamp(&g_tilt, g_tilt.target_angle + tilt_step);
        g_pan.target_angle = next_pan_target;
        g_tilt.target_angle = next_tilt_target;
        pthread_mutex_unlock(&g_servo_lock);
        if (pan_step != 0) {
            g_last_pan_target_ms = now_ms;
        }

        printf("servo: target pan=%d.%d tilt=%d.%d step=(%d.%d,%d.%d)\n",
            next_pan_target / APP_SERVO_ANGLE_SCALE, abs(next_pan_target % APP_SERVO_ANGLE_SCALE),
            next_tilt_target / APP_SERVO_ANGLE_SCALE, abs(next_tilt_target % APP_SERVO_ANGLE_SCALE),
            pan_step / APP_SERVO_ANGLE_SCALE, abs(pan_step % APP_SERVO_ANGLE_SCALE),
            tilt_step / APP_SERVO_ANGLE_SCALE, abs(tilt_step % APP_SERVO_ANGLE_SCALE));
    }
}
