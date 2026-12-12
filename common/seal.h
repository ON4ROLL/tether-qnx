/* Tamper-evident sealing for the guardian's decision log. Each line carries
 * the SHA-256 of the previous line's seal plus its own text, so changing or
 * removing any earlier line breaks every seal after it. Pure C, no OS calls. */
#ifndef TETHER_SEAL_H
#define TETHER_SEAL_H

#include <stddef.h>
#include <stdint.h>

#define SEAL_HEX 65                      /* 64 hex digits and the terminator */
#define SEAL_FIRST "0000000000000000000000000000000000000000000000000000000000000000"

void sha256(const void *data, size_t len, uint8_t out[32]);

/* seal = SHA-256(prev seal as hex text, then the line's text), as hex. */
void seal_line(const char *prev_hex, const char *text, char out_hex[SEAL_HEX]);

#endif
