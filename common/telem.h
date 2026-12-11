/* One-line JSON telemetry: printed locally and, when TETHER_TELEM=ip:port
 * is set, also sent as UDP datagrams to the dashboard on the host. */
#ifndef TETHER_TELEM_H
#define TETHER_TELEM_H
#include <stdint.h>

void telem_init(const char *src);
/* body is a JSON fragment without braces, e.g. "\"ev\":\"pulse\",\"n\":3" */
void telem(int also_print, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
uint64_t now_ns(void);
static inline int64_t now_ms(void) { return (int64_t)(now_ns() / 1000000u); }

#endif
