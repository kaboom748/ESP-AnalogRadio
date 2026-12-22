/* SPDX-License-Identifier: GPL-3.0-or-later
 * ESP32-S3 ULP-FSM reduction of per-block TX timing measurements.
 * No radio, ADC, GPIO or interrupt access. The Xtensa measures the edges.
 */
#include "s3_ulp.h"
#include "sdkconfig.h"
#include "esp_rom_sys.h"
#include "esp32s3/ulp.h"

namespace {
// Word indices relative to the mailbox. Only the host writes the inputs.
// The host publishes Pending last, and the FSM clears it after all stores.
enum Word { Pending, PeakIn, LateIn, MissIn, Blocks, Late, Miss, Peak, Words };
constexpr unsigned base = 96;
static_assert((base + Words) * sizeof(uint32_t) <= CONFIG_ULP_COPROC_RESERVE_MEM);
volatile uint32_t *const box = RTC_SLOW_MEM + base;
bool ready;
uint32_t dropped;
s3_ulp_stats_t snapshot;

// On S3, STL and STH preserve the other half of a word. Update the high
// half only when the low half wraps to zero. R3 always points to the box.
#define INC_COUNTER(word, done) \
    I_LDL(R0, R3, word), I_ADDI(R0, R0, 1), I_STL(R0, R3, word), \
    M_BG(done, 0), \
    I_LDH(R0, R3, word), I_ADDI(R0, R0, 1), I_STH(R0, R3, word)

enum Label { CheckLate = 1, CheckMiss, CheckPeak, CheckLow, UpdatePeak, Ack, Sleep };
const ulp_insn_t program[] = {
    I_MOVI(R3, base),
    I_LDL(R0, R3, Pending), M_BL(Sleep, 1),
    INC_COUNTER(Blocks, CheckLate),
    M_LABEL(CheckLate),
    I_LDL(R0, R3, LateIn), M_BL(CheckMiss, 1),
    INC_COUNTER(Late, CheckMiss),
    M_LABEL(CheckMiss),
    I_LDL(R0, R3, MissIn), M_BL(CheckPeak, 1),
    INC_COUNTER(Miss, CheckPeak),

    // Unsigned 32-bit maximum. A borrow on subtraction means new < old.
    M_LABEL(CheckPeak),
    I_LDH(R1, R3, PeakIn), I_LDH(R2, R3, Peak),
    I_SUBR(R0, R1, R2), M_BXF(Ack), M_BXZ(CheckLow), M_BX(UpdatePeak),
    M_LABEL(CheckLow),
    I_LDL(R1, R3, PeakIn), I_LDL(R2, R3, Peak),
    I_SUBR(R0, R1, R2), M_BXF(Ack),
    M_LABEL(UpdatePeak),
    I_LDL(R1, R3, PeakIn), I_STL(R1, R3, Peak),
    I_LDH(R1, R3, PeakIn), I_STH(R1, R3, Peak),
    M_LABEL(Ack),
    I_MOVI(R0, 0), I_STL(R0, R3, Pending),
    M_LABEL(Sleep),
    I_HALT()
};
#undef INC_COUNTER
static_assert(sizeof(program) <= base * sizeof(uint32_t));

void publish(uint32_t peak, uint32_t late, uint32_t missed) {
    box[PeakIn] = peak;
    box[LateIn] = late != 0;
    box[MissIn] = missed != 0;
    asm volatile("memw" ::: "memory");
    box[Pending] = 1;
}

bool wait_idle() {
    for (unsigned n = 0; n < 200; ++n) {
        if (!box[Pending]) return true;
        esp_rom_delay_us(25);
    }
    return !box[Pending];
}

bool test_program() {
    // Exercise carry, both comparisons and independent late/miss counters.
    box[Blocks] = 0xffff;
    publish(0xfffe, 7, 0);
    if (!wait_idle() || box[Peak] != 0xfffe || box[Blocks] != 0x10000) return false;
    publish(0x10005, 0, 1);
    if (!wait_idle() || box[Peak] != 0x10005) return false;
    publish(0xffff, 2, 0);
    if (!wait_idle() || box[Peak] != 0x10005) return false;
    publish(0x10001, 0, 0);
    return wait_idle() && box[Blocks] == 0x10003 && box[Late] == 2 &&
           box[Miss] == 1 && box[Peak] == 0x10005;
}
} // namespace

bool s3_ulp_begin(void) {
    if (ready) return true;
    ulp_timer_stop();
    esp_rom_delay_us(250); // Let any in-flight pass finish before reloading.
    for (unsigned i = 0; i < Words; ++i) box[i] = 0;
    size_t count = sizeof(program) / sizeof(program[0]);
    if (ulp_process_macros_and_load(0, program, &count) != ESP_OK ||
        ulp_set_wakeup_period(0, 500) != ESP_OK ||
        ulp_run(0) != ESP_OK || !test_program()) {
        ulp_timer_stop();
        return false;
    }
    // The FSM is idle and won't write these words until the next publish.
    for (unsigned i = Blocks; i < Words; ++i) box[i] = 0;
    ready = true;
    return true;
}

bool s3_ulp_selftest(void) { return ready; }

bool s3_ulp_submit(uint32_t peak, uint32_t late, uint32_t missed) {
    if (!ready || box[Pending]) {
        ++dropped;
        return false;
    }
    publish(peak, late, missed);
    return true;
}

s3_ulp_stats_t s3_ulp_stats(void) {
    snapshot.ready = ready;
    snapshot.selftest_ok = s3_ulp_selftest();
    snapshot.dropped = dropped;
    snapshot.pending = ready && !wait_idle();
    if (ready && !snapshot.pending) {
        snapshot.blocks = box[Blocks];
        snapshot.late_blocks = box[Late];
        snapshot.missed_blocks = box[Miss];
        snapshot.max_late_cycles = box[Peak];
    }
    return snapshot;
}
