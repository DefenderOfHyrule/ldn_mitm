#pragma once

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/types.h>
#include <sys/time.h>

#ifndef SSIZE_MAX
#define SSIZE_MAX LONG_MAX
#endif

#ifdef __cplusplus
extern "C" {
#endif

void ldn_lwip_diag(const char *fmt, ...);
void ldn_lwip_assert(const char *message, const char *file, int line);
uint32_t ldn_lwip_rand(void);

#ifdef __cplusplus
}
#endif

#define LWIP_PLATFORM_DIAG(x)               do { ldn_lwip_diag x; } while (0)
#define LWIP_PLATFORM_ASSERT(x)             ldn_lwip_assert((x), __FILE__, __LINE__)
#define LWIP_RAND()                         ldn_lwip_rand()

#ifndef BYTE_ORDER
#define BYTE_ORDER LITTLE_ENDIAN
#endif
