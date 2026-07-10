#ifndef APP_SERVO_H
#define APP_SERVO_H

#include "sample_comm.h"

td_s32 app_servo_start(void);
void app_servo_stop(void);
void app_servo_track_face(td_bool valid, td_u32 cx, td_u32 cy, td_u32 frame_width, td_u32 frame_height);

#endif
