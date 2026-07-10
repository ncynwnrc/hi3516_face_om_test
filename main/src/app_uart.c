#include "app_uart.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#define APP_UART_DEFAULT_DEVICE "/dev/ttyAMA2"
#define APP_UART_DEFAULT_BAUD 115200
#define APP_UART_TX_BUFFER_SIZE 96

static td_s32 g_uart_fd = -1;

static speed_t app_uart_get_speed(td_u32 baud_rate)
{
    switch (baud_rate) {
        case 9600:
            return B9600;
        case 19200:
            return B19200;
        case 38400:
            return B38400;
        case 57600:
            return B57600;
        case 115200:
            return B115200;
        case 230400:
            return B230400;
        default:
            return B115200;
    }
}

static td_s32 app_uart_configure(td_s32 fd, td_u32 baud_rate)
{
    struct termios options;
    speed_t speed = app_uart_get_speed(baud_rate);

    if (tcgetattr(fd, &options) != 0) {
        printf("uart: tcgetattr failed, errno=%d\n", errno);
        return TD_FAILURE;
    }

    cfmakeraw(&options);
    cfsetispeed(&options, speed);
    cfsetospeed(&options, speed);
    options.c_cflag |= (CLOCAL | CREAD);
    options.c_cflag &= ~CRTSCTS;
    options.c_cflag &= ~CSTOPB;
    options.c_cflag &= ~PARENB;
    options.c_cflag &= ~CSIZE;
    options.c_cflag |= CS8;
    options.c_iflag &= ~(IXON | IXOFF | IXANY);
    options.c_cc[VMIN] = 0;
    options.c_cc[VTIME] = 1;

    if (tcsetattr(fd, TCSANOW, &options) != 0) {
        printf("uart: tcsetattr failed, errno=%d\n", errno);
        return TD_FAILURE;
    }

    (void)tcflush(fd, TCIOFLUSH);
    return TD_SUCCESS;
}

td_s32 app_uart_start(const td_char *dev_name, td_u32 baud_rate)
{
    const td_char *uart_dev = (dev_name == TD_NULL || dev_name[0] == '\0') ? APP_UART_DEFAULT_DEVICE : dev_name;
    td_u32 uart_baud = (baud_rate == 0) ? APP_UART_DEFAULT_BAUD : baud_rate;
    td_s32 fd;

    if (g_uart_fd >= 0) {
        return TD_SUCCESS;
    }

    fd = open(uart_dev, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        printf("uart: open %s failed, errno=%d\n", uart_dev, errno);
        return TD_FAILURE;
    }

    if (app_uart_configure(fd, uart_baud) != TD_SUCCESS) {
        (void)close(fd);
        return TD_FAILURE;
    }

    g_uart_fd = fd;
    printf("uart: %s opened at %u 8N1\n", uart_dev, uart_baud);
    return TD_SUCCESS;
}

void app_uart_stop(void)
{
    if (g_uart_fd >= 0) {
        (void)close(g_uart_fd);
        g_uart_fd = -1;
    }
}

td_bool app_uart_is_started(void)
{
    return (g_uart_fd >= 0) ? TD_TRUE : TD_FALSE;
}

td_s32 app_uart_send_face(td_bool valid, td_u32 cx, td_u32 cy, td_u32 width, td_u32 height, td_u32 confidence)
{
    char buffer[APP_UART_TX_BUFFER_SIZE];
    int len;
    ssize_t written;

    if (g_uart_fd < 0) {
        return TD_FAILURE;
    }

    if (confidence > 100) {
        confidence = 100;
    }

    len = snprintf(buffer, sizeof(buffer), "FACE,%u,%u,%u,%u,%u,%u\n",
        valid == TD_TRUE ? 1U : 0U, cx, cy, width, height, confidence);
    if (len <= 0 || len >= (int)sizeof(buffer)) {
        return TD_FAILURE;
    }

    written = write(g_uart_fd, buffer, (size_t)len);
    if (written != len) {
        return TD_FAILURE;
    }

    return TD_SUCCESS;
}
