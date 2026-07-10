#include "app_portal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <dirent.h>

#define APP_AP_IF "wlan0"
#define APP_AP_IP "192.168.4.1"
#define APP_AP_CLIENT_IP "192.168.4.10"
#define APP_AP_SSID "Hi3516-Setup"
#define APP_AP_PASS ""
#define APP_DNS_PORT 53
#define APP_DHCP_SERVER_PORT 67
#define APP_HTTP_PORT 80
#define APP_HTTP_ALT_PORT 8080
#define APP_PORTAL_BUF_SIZE 1536
#define APP_HTTP_MAX_REQ (32 * 1024 * 1024)
#define APP_REGISTER_BASE_DIR "/data/register_faces"
#define APP_FACE_BASE_DIR "/data/face"
#define APP_DEFAULT_USER_ID "user_001"
#define APP_REGISTER_REQUEST_PATH "/tmp/face_register_request"
#define APP_RELOAD_REQUEST_PATH "/tmp/face_reload_request"
#define APP_PORTAL_URL "http://192.168.4.1/"

static pid_t g_portal_pid = -1;
static pthread_t g_portal_thread;
static td_bool g_portal_started = TD_FALSE;
static td_bool g_portal_stop = TD_FALSE;

static int app_run_cmd(const char *cmd)
{
    int ret;
    printf("[portal] $ %s\n", cmd);
    ret = system(cmd);
    if (ret != 0) {
        printf("[portal] command failed: %s ret=%d\n", cmd, ret);
    }
    return ret;
}

static const char *app_find_hostapd(void)
{
    static const char *paths[] = {
        "/root/hostapd",
        "/bin/hostapd",
        "/usr/bin/hostapd",
        "/sbin/hostapd",
        TD_NULL
    };
    int i;
    for (i = 0; paths[i] != TD_NULL; i++) {
        if (access(paths[i], X_OK) == 0) {
            return paths[i];
        }
    }
    return "hostapd";
}

static void app_load_ko_if_exists(const char *name)
{
    char cmd[256];
    const char *dirs[] = {"/root", "/drv/ko/extdrv", "/drv/ko", "/ws73", "/etc/ws73", TD_NULL};
    int i;

    for (i = 0; dirs[i] != TD_NULL; i++) {
        snprintf(cmd, sizeof(cmd), "test -f %s/%s.ko && insmod %s/%s.ko 2>/dev/null || true",
            dirs[i], name, dirs[i], name);
        (void)app_run_cmd(cmd);
    }
}

static int app_write_hostapd_conf(void)
{
    FILE *fp = fopen("/tmp/hostapd_portal.conf", "w");
    if (fp == TD_NULL) {
        perror("[portal] fopen hostapd conf");
        return -1;
    }
    fprintf(fp,
        "interface=%s\n"
        "driver=nl80211\n"
        "ssid=%s\n"
        "hw_mode=g\n"
        "channel=6\n"
        "ieee80211n=1\n"
        "wmm_enabled=1\n"
        "ap_isolate=0\n"
        "auth_algs=1\n"
        "ignore_broadcast_ssid=0\n",
        APP_AP_IF, APP_AP_SSID);
    fclose(fp);
    return 0;
}

static int app_portal_prepare_ap(void)
{
    char cmd[512];
    const char *hostapd;

    (void)app_run_cmd("killall wpa_supplicant 2>/dev/null || true");
    (void)app_run_cmd("killall udhcpc 2>/dev/null || true");
    (void)app_run_cmd("killall hostapd 2>/dev/null || true");

    app_load_ko_if_exists("plat_soc");
    app_load_ko_if_exists("wifi_soc");
    sleep(1);

    snprintf(cmd, sizeof(cmd), "ifconfig %s up", APP_AP_IF);
    if (app_run_cmd(cmd) != 0) {
        printf("[portal] %s not ready, AP disabled\n", APP_AP_IF);
        return -1;
    }
    snprintf(cmd, sizeof(cmd), "ifconfig %s %s netmask 255.255.255.0", APP_AP_IF, APP_AP_IP);
    if (app_run_cmd(cmd) != 0) {
        return -1;
    }
    if (app_write_hostapd_conf() != 0) {
        return -1;
    }

    hostapd = app_find_hostapd();
    snprintf(cmd, sizeof(cmd),
        "LD_LIBRARY_PATH=/root:/bin:/lib:/usr/lib:$LD_LIBRARY_PATH %s -B /tmp/hostapd_portal.conf",
        hostapd);
    if (app_run_cmd(cmd) != 0) {
        printf("[portal] hostapd start failed\n");
        return -1;
    }
    sleep(1);
    snprintf(cmd, sizeof(cmd), "ifconfig %s %s netmask 255.255.255.0", APP_AP_IF, APP_AP_IP);
    (void)app_run_cmd(cmd);
    snprintf(cmd, sizeof(cmd), "route add -net 192.168.4.0 netmask 255.255.255.0 dev %s 2>/dev/null || true",
        APP_AP_IF);
    (void)app_run_cmd(cmd);
    printf("[portal] AP ready: ssid=%s open ip=%s\n", APP_AP_SSID, APP_AP_IP);
    return 0;
}

static int app_make_udp_socket(int port, int broadcast)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    int yes = 1;
    struct sockaddr_in addr;

    if (fd < 0) {
        perror("[portal] socket udp");
        return -1;
    }
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    (void)setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, APP_AP_IF, strlen(APP_AP_IF) + 1);
    if (broadcast) {
        (void)setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
    }
    (void)memset_s(&addr, sizeof(addr), 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("[portal] bind udp");
        close(fd);
        return -1;
    }
    return fd;
}

static int app_make_tcp_socket(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    int yes = 1;
    struct sockaddr_in addr;

    if (fd < 0) {
        perror("[portal] socket tcp");
        return -1;
    }
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    (void)memset_s(&addr, sizeof(addr), 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(fd, 8) < 0) {
        perror("[portal] bind/listen tcp");
        close(fd);
        return -1;
    }
    printf("[portal] tcp listen 0.0.0.0:%d on %s\n", port, APP_AP_IF);
    return fd;
}

static uint8_t *app_dhcp_opt(uint8_t *p, uint8_t code, const void *data, uint8_t len)
{
    *p++ = code;
    *p++ = len;
    (void)memcpy_s(p, len, data, len);
    return p + len;
}

static int app_get_dhcp_msg_type(const uint8_t *pkt, int len)
{
    int i = 240;
    while (i + 1 < len) {
        uint8_t code = pkt[i++];
        uint8_t opt_len;
        if (code == 255) {
            break;
        }
        if (code == 0) {
            continue;
        }
        if (i >= len) {
            break;
        }
        opt_len = pkt[i++];
        if (i + opt_len > len) {
            break;
        }
        if (code == 53 && opt_len == 1) {
            return pkt[i];
        }
        i += opt_len;
    }
    return 0;
}

static void app_handle_dhcp(int fd)
{
    uint8_t req[APP_PORTAL_BUF_SIZE];
    uint8_t resp[APP_PORTAL_BUF_SIZE];
    struct sockaddr_in src;
    struct sockaddr_in dst;
    socklen_t slen = sizeof(src);
    ssize_t n = recvfrom(fd, req, sizeof(req), 0, (struct sockaddr *)&src, &slen);
    uint8_t *p;
    uint8_t msg_type;
    uint32_t lease = htonl(3600);
    uint32_t server = inet_addr(APP_AP_IP);
    uint32_t mask = inet_addr("255.255.255.0");
    uint32_t router = inet_addr(APP_AP_IP);
    uint32_t dns = inet_addr(APP_AP_IP);
    uint32_t bcast = inet_addr("192.168.4.255");
    uint32_t renewal = htonl(1800);
    uint32_t rebinding = htonl(3150);
    const char *portal_url = APP_PORTAL_URL;
    int req_type;
    size_t send_len;

    if (n < 240) {
        return;
    }
    req_type = app_get_dhcp_msg_type(req, (int)n);
    msg_type = (req_type == 3) ? 5 : 2;
    (void)memset_s(resp, sizeof(resp), 0, sizeof(resp));
    resp[0] = 2;
    resp[1] = req[1];
    resp[2] = req[2];
    resp[3] = req[3];
    (void)memcpy_s(resp + 4, sizeof(resp) - 4, req + 4, 4);
    (void)memcpy_s(resp + 10, sizeof(resp) - 10, req + 10, 2);
    *(uint32_t *)(resp + 16) = inet_addr(APP_AP_CLIENT_IP);
    (void)memcpy_s(resp + 20, sizeof(resp) - 20, &server, 4);
    (void)memcpy_s(resp + 28, sizeof(resp) - 28, req + 28, 16);
    resp[236] = 99;
    resp[237] = 130;
    resp[238] = 83;
    resp[239] = 99;
    p = resp + 240;
    p = app_dhcp_opt(p, 53, &msg_type, 1);
    p = app_dhcp_opt(p, 54, &server, 4);
    p = app_dhcp_opt(p, 51, &lease, 4);
    p = app_dhcp_opt(p, 1, &mask, 4);
    p = app_dhcp_opt(p, 3, &router, 4);
    p = app_dhcp_opt(p, 6, &dns, 4);
    p = app_dhcp_opt(p, 28, &bcast, 4);
    p = app_dhcp_opt(p, 58, &renewal, 4);
    p = app_dhcp_opt(p, 59, &rebinding, 4);
    p = app_dhcp_opt(p, 114, portal_url, (uint8_t)strlen(portal_url));
    p = app_dhcp_opt(p, 160, portal_url, (uint8_t)strlen(portal_url));
    p = app_dhcp_opt(p, 252, portal_url, (uint8_t)strlen(portal_url));
    *p++ = 255;
    send_len = (size_t)(p - resp);
    if (send_len < 300) {
        send_len = 300;
    }

    (void)memset_s(&dst, sizeof(dst), 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    dst.sin_port = htons(68);
    (void)sendto(fd, resp, send_len, 0, (struct sockaddr *)&dst, sizeof(dst));
    printf("[portal] dhcp %s -> %s for %s\n",
        req_type == 3 ? "REQUEST" : (req_type == 1 ? "DISCOVER" : "UNKNOWN"),
        msg_type == 5 ? "ACK" : "OFFER", APP_AP_CLIENT_IP);
}

static void app_handle_dns(int fd)
{
    uint8_t req[APP_PORTAL_BUF_SIZE];
    uint8_t resp[APP_PORTAL_BUF_SIZE];
    struct sockaddr_in src;
    socklen_t slen = sizeof(src);
    ssize_t n = recvfrom(fd, req, sizeof(req), 0, (struct sockaddr *)&src, &slen);
    int qend = 12;
    uint8_t *p;
    uint32_t ip = inet_addr(APP_AP_IP);

    if (n < 12) {
        return;
    }
    while (qend < n && req[qend] != 0) {
        qend += req[qend] + 1;
    }
    if (qend + 5 > n) {
        return;
    }
    qend += 5;
    (void)memcpy_s(resp, sizeof(resp), req, (size_t)qend);
    resp[2] = 0x81;
    resp[3] = 0x80;
    resp[6] = 0x00;
    resp[7] = 0x01;
    p = resp + qend;
    *p++ = 0xc0;
    *p++ = 0x0c;
    *p++ = 0x00;
    *p++ = 0x01;
    *p++ = 0x00;
    *p++ = 0x01;
    *p++ = 0x00;
    *p++ = 0x00;
    *p++ = 0x00;
    *p++ = 0x3c;
    *p++ = 0x00;
    *p++ = 0x04;
    (void)memcpy_s(p, 4, &ip, 4);
    p += 4;
    (void)sendto(fd, resp, (size_t)(p - resp), 0, (struct sockaddr *)&src, slen);
    printf("[portal] dns query -> %s\n", APP_AP_IP);
}

static const unsigned char *app_memmem(const unsigned char *haystack, size_t hay_len,
    const unsigned char *needle, size_t needle_len)
{
    size_t i;
    if (needle_len == 0 || hay_len < needle_len) {
        return TD_NULL;
    }
    for (i = 0; i <= hay_len - needle_len; i++) {
        if (memcmp(haystack + i, needle, needle_len) == 0) {
            return haystack + i;
        }
    }
    return TD_NULL;
}

static int app_get_content_length(const char *headers)
{
    const char *p = strcasestr(headers, "Content-Length:");
    if (p == TD_NULL) {
        return 0;
    }
    p += strlen("Content-Length:");
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    return atoi(p);
}

static int app_extract_boundary(const char *headers, char *boundary, size_t boundary_size)
{
    const char *p = strcasestr(headers, "boundary=");
    size_t i = 0;
    if (p == TD_NULL) {
        return -1;
    }
    p += strlen("boundary=");
    while (*p != '\0' && *p != '\r' && *p != '\n' && *p != ';' && i + 1 < boundary_size) {
        boundary[i++] = *p++;
    }
    boundary[i] = '\0';
    return i > 0 ? 0 : -1;
}

static int app_sanitize_user_id(const char *input, char *output, size_t output_size)
{
    size_t i;
    size_t out = 0;

    if (output_size == 0) {
        return -1;
    }
    output[0] = '\0';
    if (input == TD_NULL || input[0] == '\0') {
        input = APP_DEFAULT_USER_ID;
    }
    for (i = 0; input[i] != '\0' && out + 1 < output_size; i++) {
        char c = input[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '_' || c == '-') {
            output[out++] = c;
        }
    }
    output[out] = '\0';
    return out > 0 ? 0 : -1;
}

static int app_next_register_index(const char *register_dir)
{
    int i;
    char path[128];
    (void)mkdir("/data", 0755);
    (void)mkdir(APP_REGISTER_BASE_DIR, 0755);
    (void)mkdir(register_dir, 0755);
    for (i = 1; i < 1000; i++) {
        snprintf(path, sizeof(path), "%s/%03d.jpg", register_dir, i);
        if (access(path, F_OK) != 0) {
            return i;
        }
    }
    return -1;
}

static void app_clear_register_dir(const char *register_dir)
{
    DIR *dir;
    struct dirent *ent;

    (void)mkdir("/data", 0755);
    (void)mkdir(APP_REGISTER_BASE_DIR, 0755);
    (void)mkdir(register_dir, 0755);
    dir = opendir(register_dir);
    if (dir == TD_NULL) {
        return;
    }
    while ((ent = readdir(dir)) != TD_NULL) {
        char path[160];
        const char *name = ent->d_name;
        size_t len = strlen(name);
        if (len < 4) {
            continue;
        }
        if (strcasestr(name, ".jpg") == TD_NULL && strcasestr(name, ".jpeg") == TD_NULL &&
            strcasestr(name, ".png") == TD_NULL) {
            continue;
        }
        snprintf(path, sizeof(path), "%s/%s", register_dir, name);
        (void)unlink(path);
    }
    closedir(dir);
}

static void app_delete_register_dir(const char *register_dir)
{
    app_clear_register_dir(register_dir);
    (void)rmdir(register_dir);
}

static void app_queue_reload_request(void)
{
    FILE *fp = fopen(APP_RELOAD_REQUEST_PATH, "w");
    if (fp != TD_NULL) {
        fprintf(fp, "reload\n");
        fclose(fp);
        printf("[portal] reload request queued: %s\n", APP_RELOAD_REQUEST_PATH);
    }
}

static int app_extract_multipart_field(const unsigned char *body, size_t body_len, const char *boundary,
    const char *field_name, char *value, size_t value_size)
{
    char marker[160];
    size_t marker_len;
    const unsigned char *pos = body;
    const unsigned char *end = body + body_len;

    if (value_size == 0) {
        return -1;
    }
    value[0] = '\0';
    snprintf(marker, sizeof(marker), "--%s", boundary);
    marker_len = strlen(marker);
    while (pos < end) {
        const unsigned char *part = app_memmem(pos, (size_t)(end - pos), (const unsigned char *)marker, marker_len);
        const unsigned char *hdr_end;
        const unsigned char *data;
        const unsigned char *next;
        char needle[80];
        size_t data_len;

        if (part == TD_NULL) {
            break;
        }
        part += marker_len;
        if (part + 2 <= end && part[0] == '-' && part[1] == '-') {
            break;
        }
        if (part + 2 > end || part[0] != '\r' || part[1] != '\n') {
            pos = part;
            continue;
        }
        part += 2;
        hdr_end = app_memmem(part, (size_t)(end - part), (const unsigned char *)"\r\n\r\n", 4);
        if (hdr_end == TD_NULL) {
            break;
        }
        snprintf(needle, sizeof(needle), "name=\"%s\"", field_name);
        if (app_memmem(part, (size_t)(hdr_end - part), (const unsigned char *)needle, strlen(needle)) == TD_NULL) {
            pos = hdr_end + 4;
            continue;
        }
        if (app_memmem(part, (size_t)(hdr_end - part), (const unsigned char *)"filename=", 9) != TD_NULL) {
            pos = hdr_end + 4;
            continue;
        }
        data = hdr_end + 4;
        next = app_memmem(data, (size_t)(end - data), (const unsigned char *)marker, marker_len);
        if (next == TD_NULL) {
            break;
        }
        data_len = (size_t)(next - data);
        while (data_len > 0 && (data[data_len - 1] == '\r' || data[data_len - 1] == '\n')) {
            data_len--;
        }
        if (data_len >= value_size) {
            data_len = value_size - 1;
        }
        (void)memcpy_s(value, value_size, data, data_len);
        value[data_len] = '\0';
        return 0;
    }
    return -1;
}

static int app_save_multipart_files(const unsigned char *body, size_t body_len, const char *boundary,
    const char *register_dir)
{
    char marker[160];
    size_t marker_len;
    const unsigned char *pos = body;
    const unsigned char *end = body + body_len;
    int saved = 0;

    snprintf(marker, sizeof(marker), "--%s", boundary);
    marker_len = strlen(marker);
    while (pos < end) {
        const unsigned char *part = app_memmem(pos, (size_t)(end - pos), (const unsigned char *)marker, marker_len);
        const unsigned char *hdr_end;
        const unsigned char *data;
        const unsigned char *next;
        size_t data_len;
        int index;
        char path[128];
        FILE *fp;

        if (part == TD_NULL) {
            break;
        }
        part += marker_len;
        if (part + 2 <= end && part[0] == '-' && part[1] == '-') {
            break;
        }
        if (part + 2 > end || part[0] != '\r' || part[1] != '\n') {
            pos = part;
            continue;
        }
        part += 2;
        hdr_end = app_memmem(part, (size_t)(end - part), (const unsigned char *)"\r\n\r\n", 4);
        if (hdr_end == TD_NULL) {
            break;
        }
        data = hdr_end + 4;
        if (app_memmem(part, (size_t)(hdr_end - part), (const unsigned char *)"filename=", 9) == TD_NULL) {
            pos = data;
            continue;
        }
        next = app_memmem(data, (size_t)(end - data), (const unsigned char *)marker, marker_len);
        if (next == TD_NULL) {
            break;
        }
        data_len = (size_t)(next - data);
        if (data_len >= 2 && data[data_len - 2] == '\r' && data[data_len - 1] == '\n') {
            data_len -= 2;
        }
        if (data_len < 16) {
            pos = next;
            continue;
        }

        index = app_next_register_index(register_dir);
        if (index < 0) {
            break;
        }
        snprintf(path, sizeof(path), "%s/%03d.jpg", register_dir, index);
        fp = fopen(path, "wb");
        if (fp == TD_NULL) {
            printf("[portal] save failed: %s\n", path);
            pos = next;
            continue;
        }
        (void)fwrite(data, 1, data_len, fp);
        fclose(fp);
        printf("[portal] uploaded face photo: %s size=%zu\n", path, data_len);
        saved++;
        pos = next;
    }
    return saved;
}

static void app_send_http_response(int cfd, const char *content_type, const char *body)
{
    char header[512];
    (void)snprintf(header, sizeof(header),
        "HTTP/1.1 200 OK\r\nContent-Type: %s\r\n"
        "Cache-Control: no-store\r\nConnection: close\r\nContent-Length: %zu\r\n\r\n",
        content_type, strlen(body));
    (void)send(cfd, header, strlen(header), 0);
    (void)send(cfd, body, strlen(body), 0);
}

static void app_send_http_redirect(int cfd)
{
    const char *body = "<html><head><meta http-equiv='refresh' content='0;url=http://192.168.4.1/'></head></html>";
    char header[512];

    (void)snprintf(header, sizeof(header),
        "HTTP/1.1 302 Found\r\n"
        "Location: http://%s/\r\n"
        "Content-Type: text/html; charset=utf-8\r\n"
        "Cache-Control: no-store\r\n"
        "Connection: close\r\n"
        "Content-Length: %zu\r\n\r\n",
        APP_AP_IP, strlen(body));
    (void)send(cfd, header, strlen(header), 0);
    (void)send(cfd, body, strlen(body), 0);
}

static void app_send_main_page(int cfd)
{
    char page[8192];
    size_t used = 0;
    DIR *dir;
    struct dirent *ent;
    int count = 0;

    used += (size_t)snprintf(page + used, sizeof(page) - used,
        "<!doctype html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<meta charset='utf-8'><title>&#20154;&#33080;&#31649;&#29702;</title><style>"
        "*{box-sizing:border-box}body{font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',sans-serif;margin:0;background:#eef2f7;color:#162033}"
        ".wrap{max-width:560px;margin:0 auto;padding:22px 16px 32px}.head{padding:18px 2px 14px}"
        ".head h1{font-size:26px;margin:0 0 8px}.head p{margin:0;color:#617086;font-size:15px;line-height:1.5}"
        ".box{background:#fff;padding:20px;border-radius:14px;box-shadow:0 8px 24px rgba(22,32,51,.08);margin:14px 0}"
        ".title{font-size:18px;font-weight:700;margin:0 0 14px}.label{font-size:13px;color:#617086;margin:12px 0 6px}"
        "input,button,a.pick{width:100%%;box-sizing:border-box;margin:0 0 10px;padding:13px 14px;font-size:16px;border-radius:10px}"
        "input{border:1px solid #d6dde8;background:#fbfcfe;color:#162033}input[type=file]{padding:11px;background:#fff}"
        "button,a.pick{display:block;text-align:center;text-decoration:none;background:#1769e0;color:white;border:0;font-weight:700}"
        "button:active,a.pick:active{transform:scale(.99)}.hint{color:#617086;font-size:14px;line-height:1.5;margin:8px 0 0}"
        ".count{font-size:14px;color:#334155;margin:2px 0 12px}.user{display:flex;align-items:center;justify-content:space-between;border:1px solid #e3e8f0;border-radius:12px;padding:12px 14px;margin:10px 0;background:#fbfcfe}"
        ".avatar{display:inline-flex;width:30px;height:30px;border-radius:50%%;align-items:center;justify-content:center;background:#e8f1ff;color:#1769e0;font-weight:700;margin-right:10px}"
        ".uname{display:flex;align-items:center;font-weight:700}.del{color:#b42318;text-decoration:none;font-size:14px;padding:7px 10px;border-radius:8px;background:#fff1f0}"
        "#status{font-size:14px;color:#17603a;margin-top:8px}</style></head>"
        "<body><main class='wrap'><div class='head'><h1>&#20154;&#33080;&#31649;&#29702;</h1><p>&#28155;&#21152;&#12289;&#26356;&#26032;&#25110;&#21024;&#38500;&#35774;&#22791;&#19978;&#30340;&#35782;&#21035;&#20154;&#33080;&#12290;</p></div>"
        "<section class='box'><h2 class='title'>&#27880;&#20876;&#20154;&#33080;</h2>"
        "<form id='f' method='post' action='/upload' enctype='multipart/form-data'>"
        "<div class='label'>&#20154;&#21592;&#32534;&#21495;</div>"
        "<input id='user' name='user_id' value='user_001' placeholder='Person ID, e.g. user_001'>"
        "<div class='label'>&#20154;&#33080;&#29031;&#29255;</div>"
        "<input id='files' name='faces' type='file' accept='image/*' multiple>"
        "<div id='count' class='count'>&#26410;&#36873;&#25321;&#29031;&#29255;</div>"
        "<button type='submit'>&#19978;&#20256;&#24182;&#27880;&#20876;</button></form>"
        "<div id='status'></div>"
        "<p id='savepath' class='hint'>&#23558;&#26356;&#26032; user_001 &#30340;&#20154;&#33080;&#20449;&#24687;&#12290;</p></section>"
        "<section class='box'><h2 class='title'>&#24050;&#27880;&#20876;&#20154;&#21592;</h2>");

    dir = opendir(APP_FACE_BASE_DIR);
    if (dir != TD_NULL) {
        while ((ent = readdir(dir)) != TD_NULL && used < sizeof(page) - 512) {
            char user_id[64];
            size_t len = strlen(ent->d_name);
            if (len <= 4 || strcmp(ent->d_name + len - 4, ".bin") != 0) {
                continue;
            }
            snprintf(user_id, sizeof(user_id), "%.*s", (int)(len - 4), ent->d_name);
            used += (size_t)snprintf(page + used, sizeof(page) - used,
                "<div class='user'><span class='uname'><span class='avatar'>&#20154;</span>%s</span><a class='del' href='/delete?user=%s' onclick=\"return confirm('&#21024;&#38500; %s ?')\">&#21024;&#38500;</a></div>",
                user_id, user_id, user_id);
            count++;
        }
        closedir(dir);
    }
    if (count == 0 && used < sizeof(page) - 128) {
        used += (size_t)snprintf(page + used, sizeof(page) - used,
            "<p class='hint'>&#36824;&#27809;&#26377;&#27880;&#20876;&#20154;&#21592;&#12290;&#35831;&#20808;&#28155;&#21152;&#19968;&#32452;&#20154;&#33080;&#29031;&#29255;&#12290;</p>");
    }
    (void)snprintf(page + used, sizeof(page) - used,
        "</section></main><script>"
        "async function compress(file){return new Promise((resolve,reject)=>{"
        "var img=new Image();img.onload=()=>{var m=640,w=img.width,h=img.height;"
        "if(w>h&&w>m){h=Math.round(h*m/w);w=m}else if(h>=w&&h>m){w=Math.round(w*m/h);h=m}"
        "var c=document.createElement('canvas');c.width=w;c.height=h;c.getContext('2d').drawImage(img,0,0,w,h);"
        "c.toBlob(b=>resolve(new File([b],file.name.replace(/\\.[^.]+$/,'.jpg'),{type:'image/jpeg'})),'image/jpeg',0.82);"
        "};img.onerror=reject;img.src=URL.createObjectURL(file);});}"
        "async function send(input){var s=document.getElementById('status');if(!input.files.length)return;"
        "s.textContent='Processing photos...';var fd=new FormData();fd.append('user_id',document.getElementById('user').value||'user_001');for(var i=0;i<input.files.length;i++){fd.append('faces',await compress(input.files[i]));}"
        "s.textContent='Uploading...';var r=await fetch('/upload',{method:'POST',body:fd});document.open();document.write(await r.text());document.close();}"
        "function cleanUser(v){return (v||'user_001').replace(/[^A-Za-z0-9_-]/g,'')||'user_001';}"
        "function updatePath(){document.getElementById('savepath').textContent='Ready to update '+cleanUser(document.getElementById('user').value)+'.';}"
        "document.getElementById('user').oninput=updatePath;updatePath();"
        "document.getElementById('files').onchange=e=>{var n=e.target.files.length;document.getElementById('count').textContent=n?('Selected '+n+' photo(s)'):'No photos selected';};"
        "document.getElementById('f').onsubmit=e=>{e.preventDefault();send(document.getElementById('files'));};"
        "</script></body></html>");
    app_send_http_response(cfd, "text/html; charset=utf-8", page);
}

static void app_handle_http_delete(int cfd, const char *path)
{
    const char *p = strstr(path, "user=");
    char user_id[64];
    char feature_path[160];
    char register_dir[160];
    char resp[1024];

    if (p == TD_NULL || app_sanitize_user_id(p + strlen("user="), user_id, sizeof(user_id)) != 0) {
        app_send_http_response(cfd, "text/html; charset=utf-8",
            "<!doctype html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
            "<meta charset='utf-8'><title>&#21024;&#38500;&#22833;&#36133;</title>"
            "<style>body{font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',sans-serif;margin:0;background:#eef2f7;color:#162033}.box{max-width:520px;margin:28px auto;background:white;padding:22px;border-radius:14px}a{color:#1769e0}</style></head>"
            "<body><div class='box'><h2>&#21024;&#38500;&#22833;&#36133;</h2><p>&#20154;&#21592;&#32534;&#21495;&#26080;&#25928;&#12290;</p><p><a href='/'>&#36820;&#22238;</a></p></div></body></html>");
        return;
    }
    snprintf(feature_path, sizeof(feature_path), "%s/%s.bin", APP_FACE_BASE_DIR, user_id);
    snprintf(register_dir, sizeof(register_dir), "%s/%s", APP_REGISTER_BASE_DIR, user_id);
    (void)unlink(feature_path);
    app_delete_register_dir(register_dir);
    app_queue_reload_request();
    snprintf(resp, sizeof(resp),
        "<!doctype html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<meta charset='utf-8'><title>&#24050;&#21024;&#38500;</title>"
        "<style>body{font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',sans-serif;margin:0;background:#eef2f7;color:#162033}.box{max-width:520px;margin:28px auto;background:white;padding:22px;border-radius:14px}a{color:#1769e0}</style></head>"
        "<body><div class='box'><h2>&#24050;&#21024;&#38500; %s</h2><p>&#20154;&#33080;&#20449;&#24687;&#24050;&#20174;&#35774;&#22791;&#20013;&#31227;&#38500;&#12290;</p><p><a href='/'>&#36820;&#22238;</a></p></div></body></html>",
        user_id);
    app_send_http_response(cfd, "text/html; charset=utf-8", resp);
}

static void app_handle_http_upload(int cfd, const char *headers, const unsigned char *body, size_t body_len)
{
    char boundary[128];
    char resp[1024];
    char raw_user[64];
    char user_id[64];
    char register_dir[160];
    char feature_path[160];
    int saved;

    if (app_extract_boundary(headers, boundary, sizeof(boundary)) != 0) {
        app_send_http_response(cfd, "text/plain; charset=utf-8", "missing multipart boundary\n");
        return;
    }
    if (app_extract_multipart_field(body, body_len, boundary, "user_id", raw_user, sizeof(raw_user)) != 0 ||
        app_sanitize_user_id(raw_user, user_id, sizeof(user_id)) != 0) {
        (void)snprintf(user_id, sizeof(user_id), "%s", APP_DEFAULT_USER_ID);
    }
    snprintf(register_dir, sizeof(register_dir), "%s/%s", APP_REGISTER_BASE_DIR, user_id);
    snprintf(feature_path, sizeof(feature_path), "%s/%s.bin", APP_FACE_BASE_DIR, user_id);
    app_clear_register_dir(register_dir);
    saved = app_save_multipart_files(body, body_len, boundary, register_dir);
    if (saved > 0) {
        FILE *req = fopen(APP_REGISTER_REQUEST_PATH, "w");
        if (req != TD_NULL) {
            fprintf(req, "%s\n%s\n", register_dir, feature_path);
            fclose(req);
            printf("[portal] register request queued: user=%s %s\n", user_id, APP_REGISTER_REQUEST_PATH);
        }
        snprintf(resp, sizeof(resp),
            "<!doctype html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
            "<meta charset='utf-8'><title>&#24050;&#25552;&#20132;&#27880;&#20876;</title>"
            "<style>body{font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',sans-serif;margin:0;background:#eef2f7;color:#162033}.box{max-width:520px;margin:28px auto;background:white;padding:22px;border-radius:14px}a{color:#1769e0}</style></head>"
            "<body><div class='box'><h2>&#24050;&#25552;&#20132;&#27880;&#20876;</h2><p>%s &#30340; %d &#24352;&#29031;&#29255;&#24050;&#25552;&#20132;&#12290;</p>"
            "<p>&#35774;&#22791;&#27491;&#22312;&#29983;&#25104;&#20154;&#33080;&#20449;&#24687;&#65292;&#31245;&#21518;&#21363;&#21487;&#35782;&#21035;&#12290;</p>"
            "<p><a href='/'>&#36820;&#22238;&#20154;&#33080;&#31649;&#29702;</a></p></div></body></html>",
            user_id, saved);
        app_send_http_response(cfd, "text/html; charset=utf-8", resp);
        return;
    }
    snprintf(resp, sizeof(resp),
        "<!doctype html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<meta charset='utf-8'><title>&#27880;&#20876;&#26410;&#23436;&#25104;</title>"
        "<style>body{font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',sans-serif;margin:0;background:#eef2f7;color:#162033}.box{max-width:520px;margin:28px auto;background:white;padding:22px;border-radius:14px}a{color:#1769e0}</style></head>"
        "<body><div class='box'><h2>&#27880;&#20876;&#26410;&#23436;&#25104;</h2><p>&#27809;&#26377;&#25910;&#21040;&#26377;&#25928;&#29031;&#29255;&#12290;</p>"
        "<p><a href='/'>&#36820;&#22238;&#37325;&#35797;</a></p></div></body></html>");
    app_send_http_response(cfd, "text/html; charset=utf-8", resp);
}

static void app_get_http_path(const unsigned char *req, char *path, size_t path_size)
{
    const char *text = (const char *)req;
    const char *first_space = strchr(text, ' ');
    const char *second_space;
    size_t len;

    if (path_size == 0) {
        return;
    }
    path[0] = '\0';
    if (first_space == TD_NULL) {
        return;
    }
    second_space = strchr(first_space + 1, ' ');
    if (second_space == TD_NULL || second_space <= first_space + 1) {
        return;
    }
    len = (size_t)(second_space - first_space - 1);
    if (len >= path_size) {
        len = path_size - 1;
    }
    (void)memcpy_s(path, path_size, first_space + 1, len);
    path[len] = '\0';
}

static void app_handle_http(int fd)
{
    int cfd = accept(fd, TD_NULL, TD_NULL);
    unsigned char *req;
    ssize_t n;
    int total;
    int content_len;
    const unsigned char *hdr_end;
    size_t header_len;
    size_t body_have;
    int have_headers = 0;
    char path[128];
    struct timeval recv_timeout = {30, 0};

    if (cfd < 0) {
        return;
    }
    printf("[portal] http accepted\n");
    (void)setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &recv_timeout, sizeof(recv_timeout));
    req = (unsigned char *)malloc(APP_HTTP_MAX_REQ);
    if (req == TD_NULL) {
        close(cfd);
        return;
    }
    total = 0;
    while (total < APP_HTTP_MAX_REQ) {
        n = recv(cfd, req + total, (size_t)(APP_HTTP_MAX_REQ - total), 0);
        if (n <= 0) {
            break;
        }
        total += (int)n;
        hdr_end = app_memmem(req, (size_t)total, (const unsigned char *)"\r\n\r\n", 4);
        if (hdr_end != TD_NULL) {
            char saved;
            header_len = (size_t)(hdr_end - req) + 4;
            saved = (char)req[header_len - 1];
            req[header_len - 1] = '\0';
            content_len = app_get_content_length((const char *)req);
            req[header_len - 1] = (unsigned char)saved;
            have_headers = 1;
            if (content_len > 0 && (size_t)content_len > APP_HTTP_MAX_REQ - header_len) {
                printf("[portal] upload too large: content-length=%d max=%u\n",
                    content_len, (unsigned int)(APP_HTTP_MAX_REQ - header_len));
                app_send_http_response(cfd, "text/html; charset=utf-8",
                    "<!doctype html><html><head><meta charset='utf-8'><title>文件太大</title></head>"
                    "<body><h2>照片太大</h2><p>请一次上传 1 到 3 张压缩后的照片，或在相机里选择较低分辨率。</p>"
                    "<p><a href='/'>返回</a></p></body></html>");
                free(req);
                close(cfd);
                return;
            }
            body_have = (size_t)total - header_len;
            if (content_len == 0 || body_have >= (size_t)content_len) {
                break;
            }
        }
    }

    if (have_headers != 0) {
        req[header_len - 1] = '\0';
        app_get_http_path(req, path, sizeof(path));
        printf("[portal] http request: %s\n", path[0] != '\0' ? path : "(unknown)");
        if (strncmp((const char *)req, "POST /upload", strlen("POST /upload")) == 0) {
            size_t upload_len = (size_t)total - header_len;
            printf("[portal] upload received: body=%zu content-length=%d\n", upload_len, content_len);
            if (content_len > 0 && upload_len > (size_t)content_len) {
                upload_len = (size_t)content_len;
            }
            app_handle_http_upload(cfd, (const char *)req, req + header_len, upload_len);
        } else if (strncmp(path, "/delete?user=", strlen("/delete?user=")) == 0) {
            app_handle_http_delete(cfd, path);
        } else if (strcmp(path, "/") != 0 && strcmp(path, "/index.html") != 0) {
            app_send_http_redirect(cfd);
        } else {
            app_send_main_page(cfd);
        }
    } else {
        printf("[portal] http accepted but no valid HTTP header, bytes=%d\n", total);
        app_send_main_page(cfd);
    }
    free(req);
    close(cfd);
}

static void *app_portal_thread(void *arg)
{
    int dhcp_fd;
    int dns_fd;
    int http_fd;
    int http_alt_fd;

    (void)arg;
    if (app_portal_prepare_ap() != 0) {
        return TD_NULL;
    }
    dhcp_fd = app_make_udp_socket(APP_DHCP_SERVER_PORT, 1);
    dns_fd = app_make_udp_socket(APP_DNS_PORT, 0);
    http_fd = app_make_tcp_socket(APP_HTTP_PORT);
    http_alt_fd = app_make_tcp_socket(APP_HTTP_ALT_PORT);
    if (dhcp_fd < 0 || dns_fd < 0 || http_fd < 0 || http_alt_fd < 0) {
        if (dhcp_fd >= 0) {
            close(dhcp_fd);
        }
        if (dns_fd >= 0) {
            close(dns_fd);
        }
        if (http_fd >= 0) {
            close(http_fd);
        }
        if (http_alt_fd >= 0) {
            close(http_alt_fd);
        }
        return TD_NULL;
    }

    printf("[portal] captive portal ready: http://%s/ or http://%s:%d/ ssid=%s open\n",
        APP_AP_IP, APP_AP_IP, APP_HTTP_ALT_PORT, APP_AP_SSID);
    while (g_portal_stop != TD_TRUE) {
        fd_set rfds;
        int maxfd = dhcp_fd;
        struct timeval tv = {1, 0};

        FD_ZERO(&rfds);
        FD_SET(dhcp_fd, &rfds);
        FD_SET(dns_fd, &rfds);
        FD_SET(http_fd, &rfds);
        FD_SET(http_alt_fd, &rfds);
        if (dns_fd > maxfd) {
            maxfd = dns_fd;
        }
        if (http_fd > maxfd) {
            maxfd = http_fd;
        }
        if (http_alt_fd > maxfd) {
            maxfd = http_alt_fd;
        }
        if (select(maxfd + 1, &rfds, TD_NULL, TD_NULL, &tv) <= 0) {
            continue;
        }
        if (FD_ISSET(dhcp_fd, &rfds)) {
            app_handle_dhcp(dhcp_fd);
        }
        if (FD_ISSET(dns_fd, &rfds)) {
            app_handle_dns(dns_fd);
        }
        if (FD_ISSET(http_fd, &rfds)) {
            app_handle_http(http_fd);
        }
        if (FD_ISSET(http_alt_fd, &rfds)) {
            app_handle_http(http_alt_fd);
        }
    }

    close(http_alt_fd);
    close(http_fd);
    close(dns_fd);
    close(dhcp_fd);
    return TD_NULL;
}

td_s32 app_portal_start(void)
{
    pid_t pid;

    if (g_portal_started == TD_TRUE) {
        return TD_SUCCESS;
    }
    pid = fork();
    if (pid < 0) {
        perror("[portal] fork");
        return TD_FAILURE;
    }
    if (pid == 0) {
        g_portal_stop = TD_FALSE;
        (void)app_portal_thread(TD_NULL);
        _exit(0);
    }
    g_portal_pid = pid;
    g_portal_stop = TD_FALSE;
    g_portal_started = TD_TRUE;
    printf("[portal] child process started pid=%d\n", (int)g_portal_pid);
    return TD_SUCCESS;
}

void app_portal_stop(void)
{
    if (g_portal_started == TD_TRUE) {
        if (g_portal_pid > 0) {
            (void)kill(g_portal_pid, SIGTERM);
            (void)waitpid(g_portal_pid, TD_NULL, 0);
            g_portal_pid = -1;
        } else {
            g_portal_stop = TD_TRUE;
            (void)pthread_join(g_portal_thread, TD_NULL);
        }
        g_portal_started = TD_FALSE;
    }
    (void)app_run_cmd("killall hostapd 2>/dev/null || true");
}
