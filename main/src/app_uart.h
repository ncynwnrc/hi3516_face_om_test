#ifndef APP_UART_H
#define APP_UART_H

#include "sample_comm.h"

td_s32 app_uart_start(const td_char *dev_name, td_u32 baud_rate);
void app_uart_stop(void);
td_bool app_uart_is_started(void);
td_s32 app_uart_send_face(td_bool valid, td_u32 cx, td_u32 cy, td_u32 width, td_u32 height, td_u32 confidence);

#endif
