#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#define AP_IP "192.168.4.1"
#define CLIENT_IP "192.168.4.10"
#define DNS_PORT 53
#define DHCP_SERVER_PORT 67
#define HTTP_PORT 80
#define BUF_SIZE 1536

static volatile sig_atomic_t g_stop;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static int make_udp_socket(int port, int broadcast)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    int yes = 1;
    struct sockaddr_in addr;

    if (fd < 0) {
        perror("socket udp");
        return -1;
    }
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    if (broadcast) {
        setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
    }
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind udp");
        close(fd);
        return -1;
    }
    return fd;
}

static int make_tcp_socket(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    int yes = 1;
    struct sockaddr_in addr;

    if (fd < 0) {
        perror("socket tcp");
        return -1;
    }
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(fd, 8) < 0) {
        perror("bind/listen tcp");
        close(fd);
        return -1;
    }
    return fd;
}

static uint8_t *dhcp_opt(uint8_t *p, uint8_t code, const void *data, uint8_t len)
{
    *p++ = code;
    *p++ = len;
    memcpy(p, data, len);
    return p + len;
}

static int get_dhcp_msg_type(const uint8_t *pkt, int len)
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

static void handle_dhcp(int fd)
{
    uint8_t req[BUF_SIZE];
    uint8_t resp[BUF_SIZE];
    struct sockaddr_in src;
    struct sockaddr_in dst;
    socklen_t slen = sizeof(src);
    ssize_t n = recvfrom(fd, req, sizeof(req), 0, (struct sockaddr *)&src, &slen);
    uint8_t *p;
    uint8_t msg_type;
    uint32_t lease = htonl(3600);
    uint32_t server = inet_addr(AP_IP);
    uint32_t mask = inet_addr("255.255.255.0");
    uint32_t router = inet_addr(AP_IP);
    uint32_t dns = inet_addr(AP_IP);
    uint32_t bcast = inet_addr("192.168.4.255");

    if (n < 240) {
        return;
    }
    msg_type = (get_dhcp_msg_type(req, (int)n) == 3) ? 5 : 2;
    memset(resp, 0, sizeof(resp));
    resp[0] = 2;
    resp[1] = req[1];
    resp[2] = req[2];
    resp[3] = req[3];
    memcpy(resp + 4, req + 4, 4);
    memcpy(resp + 16, &server, 4);
    *(uint32_t *)(resp + 20) = inet_addr(CLIENT_IP);
    memcpy(resp + 28, req + 28, 16);
    resp[236] = 99;
    resp[237] = 130;
    resp[238] = 83;
    resp[239] = 99;
    p = resp + 240;
    p = dhcp_opt(p, 53, &msg_type, 1);
    p = dhcp_opt(p, 54, &server, 4);
    p = dhcp_opt(p, 51, &lease, 4);
    p = dhcp_opt(p, 1, &mask, 4);
    p = dhcp_opt(p, 3, &router, 4);
    p = dhcp_opt(p, 6, &dns, 4);
    p = dhcp_opt(p, 28, &bcast, 4);
    *p++ = 255;

    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    dst.sin_port = htons(68);
    sendto(fd, resp, (size_t)(p - resp), 0, (struct sockaddr *)&dst, sizeof(dst));
    printf("[dhcp] %s %s\n", msg_type == 5 ? "ACK" : "OFFER", CLIENT_IP);
}

static void handle_dns(int fd)
{
    uint8_t req[BUF_SIZE];
    uint8_t resp[BUF_SIZE];
    struct sockaddr_in src;
    socklen_t slen = sizeof(src);
    ssize_t n = recvfrom(fd, req, sizeof(req), 0, (struct sockaddr *)&src, &slen);
    int qend = 12;
    uint8_t *p;
    uint32_t ip = inet_addr(AP_IP);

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
    memcpy(resp, req, (size_t)qend);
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
    memcpy(p, &ip, 4);
    p += 4;
    sendto(fd, resp, (size_t)(p - resp), 0, (struct sockaddr *)&src, slen);
}

static void handle_http(int fd)
{
    int cfd = accept(fd, NULL, NULL);
    char req[1024];
    const char *body =
        "<!doctype html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>Hi3516 Setup</title><style>body{font-family:sans-serif;margin:32px;background:#f5f7fb}"
        ".box{max-width:520px;margin:auto;background:white;padding:24px;border-radius:8px}"
        "input,button{width:100%;box-sizing:border-box;margin:8px 0;padding:12px;font-size:16px}"
        "button{background:#1769e0;color:white;border:0;border-radius:6px}</style></head>"
        "<body><div class='box'><h2>Hi3516 WS73 配网页面</h2>"
        "<p>热点已经连接成功。这里先做跳转页面验证，后续可以把 SSID/密码提交到板端。</p>"
        "<form method='post' action='/save'><input name='ssid' placeholder='WiFi SSID'>"
        "<input name='password' type='password' placeholder='WiFi Password'><button>保存</button></form>"
        "</div></body></html>";
    char header[512];

    if (cfd < 0) {
        return;
    }
    recv(cfd, req, sizeof(req) - 1, 0);
    snprintf(header, sizeof(header),
        "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
        "Cache-Control: no-store\r\nConnection: close\r\nContent-Length: %zu\r\n\r\n",
        strlen(body));
    send(cfd, header, strlen(header), 0);
    send(cfd, body, strlen(body), 0);
    close(cfd);
}

int main(void)
{
    int dhcp_fd;
    int dns_fd;
    int http_fd;

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    dhcp_fd = make_udp_socket(DHCP_SERVER_PORT, 1);
    dns_fd = make_udp_socket(DNS_PORT, 0);
    http_fd = make_tcp_socket(HTTP_PORT);
    if (dhcp_fd < 0 || dns_fd < 0 || http_fd < 0) {
        return 1;
    }
    printf("hi3516 ap portal ready: http://%s/\n", AP_IP);
    while (!g_stop) {
        fd_set rfds;
        int maxfd = dhcp_fd;
        struct timeval tv = {1, 0};
        FD_ZERO(&rfds);
        FD_SET(dhcp_fd, &rfds);
        FD_SET(dns_fd, &rfds);
        FD_SET(http_fd, &rfds);
        if (dns_fd > maxfd) {
            maxfd = dns_fd;
        }
        if (http_fd > maxfd) {
            maxfd = http_fd;
        }
        if (select(maxfd + 1, &rfds, NULL, NULL, &tv) <= 0) {
            continue;
        }
        if (FD_ISSET(dhcp_fd, &rfds)) {
            handle_dhcp(dhcp_fd);
        }
        if (FD_ISSET(dns_fd, &rfds)) {
            handle_dns(dns_fd);
        }
        if (FD_ISSET(http_fd, &rfds)) {
            handle_http(http_fd);
        }
    }
    close(http_fd);
    close(dns_fd);
    close(dhcp_fd);
    return 0;
}
