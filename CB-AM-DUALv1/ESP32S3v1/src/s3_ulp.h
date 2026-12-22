/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t ready, blocks, late_blocks, missed_blocks, max_late_cycles;
    uint32_t dropped, pending, selftest_ok;
} s3_ulp_stats_t;

/* Call once at startup. The startup test uses synthetic data, then resets
 * the counters. All host calls should be made from the same control task. */
bool s3_ulp_begin(void);
bool s3_ulp_selftest(void);  /* Cached startup result */

/* Submit one completed block, using per-block values (not running totals).
 * Nonblocking. A busy mailbox rejects the block and increments dropped.
 * Keep RTC accesses outside the timed TX loop. */
bool s3_ulp_submit(uint32_t max_late_cycles, uint32_t late_cells, uint32_t missed_cells);

/* For DIAG only. Waits briefly for a pending block, then returns the most
 * recent coherent snapshot. Counters are cumulative since startup. */
s3_ulp_stats_t s3_ulp_stats(void);

#ifdef __cplusplus
}
#endif
