#ifndef SD_CACHE_TEST_SWITCH_H
#define SD_CACHE_TEST_SWITCH_H

#include <stdint.h>

typedef uint64_t u64;
#ifdef SD_CACHE_TEST_REAL_CLOCK  /* tests/sd_read_ahead.c, whose card takes its time */
u64 armGetSystemTick(void);
#else
/* tests/sd_cache_device.c moves it to see kept handles go. */
extern u64 test_system_tick;
static inline u64 armGetSystemTick(void) { return test_system_tick; }
#endif
static inline u64 armTicksToNs( u64 ticks ) { return ticks; }

typedef uint32_t Result;
#define R_MODULE( result ) ((result) & 0x1ff)
#define R_DESCRIPTION( result ) (((result) >> 9) & 0x1fff)
/* What libnx was last told by the FS service on this thread. */
Result fsdevGetLastResult( void );

#endif
