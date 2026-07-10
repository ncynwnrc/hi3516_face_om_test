#ifndef APP_DETECT_H
#define APP_DETECT_H

#include "sample_comm.h"
#include "sample_common_svp.h"

td_s32 app_detect_start(const td_char *unused_model_path);
void app_detect_stop(void);
td_bool app_detect_is_started(void);
td_s32 app_detect_get_input_size(ot_size *size);
td_s32 app_detect_process_frame(const ot_video_frame_info *detect_frame,
    const ot_video_frame_info *show_frame, ot_sample_svp_rect_info *rect);

#endif
