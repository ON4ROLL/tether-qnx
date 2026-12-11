#include "telem.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

static char g_src[24] = "?";
static int g_sock = -1;
static struct sockaddr_in g_dst;

uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

void telem_init(const char *src)
{
    const char *dst = getenv("TETHER_TELEM");
    char host[64];
    char *colon;

    snprintf(g_src, sizeof g_src, "%s", src);
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (dst == NULL || *dst == '\0') return;
    snprintf(host, sizeof host, "%s", dst);
    colon = strchr(host, ':');
    if (colon == NULL) return;
    *colon = '\0';
    memset(&g_dst, 0, sizeof g_dst);
    g_dst.sin_family = AF_INET;
    g_dst.sin_port = htons((uint16_t)atoi(colon + 1));
    if (inet_pton(AF_INET, host, &g_dst.sin_addr) != 1) return;
    g_sock = socket(AF_INET, SOCK_DGRAM, 0);
}

void telem(int also_print, const char *fmt, ...)
{
    char line[1400];
    va_list ap;
    int n;

    n = snprintf(line, sizeof line, "{\"src\":\"%s\",\"t\":%lld,", g_src,
                 (long long)(now_ns() / 1000000u));
    va_start(ap, fmt);
    n += vsnprintf(line + n, sizeof line - (size_t)n - 2, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof line - 3) n = (int)sizeof line - 3;
    line[n++] = '}';
    line[n++] = '\n';
    line[n] = '\0';
    if (also_print) fputs(line, stdout);
    if (g_sock >= 0)
        (void)sendto(g_sock, line, (size_t)n, 0, (struct sockaddr *)&g_dst, sizeof g_dst);
}
