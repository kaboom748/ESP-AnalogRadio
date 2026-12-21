/* SPDX-License-Identifier: GPL-3.0-or-later
 * ESP32-S3 native estimator. Control format checked against Arduino-ESP32
 * 3.3.12 esp32s3-libs/ld/libphy.a (phy_rx_cal.o, ram_iq_est_enable and
 * set_rx_gain_cal_iq) and the S3 ROM's rom_iq_est_enable/disable and
 * rom_dc_iq_est. RF polarity, absolute gain and timing require bench tests.
 * DSP/filter conventions follow ESP-AnalogTV ESP_VIDEO_V3/FIRMWARE/iq_rx.h.
 */
#include "e32_rx.h"
#include "e32_rx_pcm.h"
#include "e32_radio.h"
#include "arduino_runtime.h"
#include <math.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_rom_sys.h"
#include "esp_wifi.h"
#include "soc/soc.h"
#include "soc/fe_reg.h"

#if !CONFIG_IDF_TARGET_ESP32S3 || DR_REG_FE_BASE != 0x60006000u
#error "This estimator map is specific to ESP32-S3"
#endif
#if defined(F_CPU) && F_CPU != 240000000L
#error "Native ESP32-S3 IQ timing requires a fixed 240 MHz CPU clock"
#endif
#ifndef E32_RX_NATIVE_HQ_IQ_HZ
#define E32_RX_NATIVE_HQ_IQ_HZ 240000u
#endif
#if E32_RX_NATIVE_HQ_IQ_HZ != 240000
#error "First native qualification uses 240000 IQ/s; higher rates require the next filter stage"
#endif
#ifndef E32_RX_EST_SAMPLES
#define E32_RX_EST_SAMPLES 64
#endif
#if E32_RX_EST_SAMPLES == 32
#define IQ_SUM_SHIFT 7u
#elif E32_RX_EST_SAMPLES == 64
#define IQ_SUM_SHIFT 8u
#elif E32_RX_EST_SAMPLES == 128
#define IQ_SUM_SHIFT 9u
#else
#error "Native estimator window must be 32, 64 or 128 samples"
#endif
#ifndef E32_RX_CIRCULAR_FM
#define E32_RX_CIRCULAR_FM 1
#endif
/* Native mean scale used by the slow gain controller. This affects gain
 * thresholds only, never IQ bit depth or estimator output. The signed
 * sum-to-mean conversion above remains lossless apart from four retained
 * fractional bits. Keep a bench override for checking the S3 ADC
 * scale against the calibrated native gain table. */
#ifndef E32_RX_ADC_BITS
#define E32_RX_ADC_BITS 10
#endif
#if E32_RX_ADC_BITS < 8 || E32_RX_ADC_BITS > 12
#error "Invalid native ADC scale"
#endif
#define GAIN_SCALE ((1u << (E32_RX_ADC_BITS + 3u)))

#define CPU_HZ 240000000u
#define SOURCE_RATE 80000000u /* Nominal FE input, not a measured sample clock. */
#define IQ_WINDOW ((unsigned)E32_RX_EST_SAMPLES)
#define EST_CTL0   (DR_REG_FE_BASE + 0x140u)
#define EST_CTL1   (DR_REG_FE_BASE + 0x144u)
#define EST_I      (DR_REG_FE_BASE + 0x15cu)
#define EST_Q      (DR_REG_FE_BASE + 0x160u)
#define EST_POWER  (DR_REG_FE_BASE + 0x164u)
#define EST_STATUS (DR_REG_FE_BASE + 0x174u)
/* DONE is a separate, read-only status. Bit 16 in CTL1 is a count bit. */
#define EST_DONE (1u << 16)
#define EST_COUNT_MASK 0x0001fffcu
#define EST_POWER_MASK (FE_IQ_EST_FORCE_PU_M | FE_IQ_EST_FORCE_PD_M)

static DRAM_ATTR int16_t robust[] = {0,22,7,-66,-40,140,127,-239,-314,353,681,-459,-1496,535,5128,7626};
static DRAM_ATTR int16_t mono[] = {3,-2,-21,-57,-106,-151,-167,-120,21,275,637,1074,1528,1927,2201,2300};
static DRAM_ATTR uint16_t angles[257];
static DRAM_ATTR uint32_t reciprocals[256];
static DRAM_ATTR e32_rx_stats_t stats;
#if CB13_BENCH_IQ
#define BENCH_IQ_PAIRS 4096u
static DRAM_ATTR int16_t bench_iq[BENCH_IQ_PAIRS][2];
static DRAM_ATTR uint32_t bench_iq_count, bench_iq_next;
static DRAM_ATTR unsigned bench_window=IQ_WINDOW;
static DRAM_ATTR unsigned bench_window_shift=IQ_SUM_SHIFT;
static bool bench_power_agc_enabled=true;
#endif
static wifi_promiscuous_filter_t quiet_filter;
static bool quiet_saved, estimator_owned;
static volatile bool active;
static uint32_t saved_ctl0, saved_ctl1, saved_est_power, estimator;
static DRAM_ATTR struct {
    uint32_t iq_rate, period, period_remainder, period_fraction;
    uint32_t decimation, taps, half, phase, index;
    const int16_t *coefficients;
    uint8_t history_index, history_valid;
    bool previous, bad_group;
    bool pcm, pcm_pending, pcm_valid;
    int32_t pcm_mpx;
    uint16_t pcm_strength;
    int32_t dc_i, dc_q, frequency_dc, old_i, old_q, mpx, signal_q4;
    int32_t last_phase;
    int32_t phase_min, phase_max, reported_min, reported_max;
    uint32_t phase_measure_count;
    int32_t history[256];
    uint32_t gain_peak;
    uint16_t gain_count;
    uint8_t gain_rails, gain_settle_left;
    bool gain_auto;
#if CB13_BENCH_IQ
    bool gain_power;
#endif
} dsp;

static inline __attribute__((always_inline)) uint32_t cycles(void)
{ return esp_cpu_get_cycle_count(); }

static inline __attribute__((always_inline)) void control(uint32_t value)
{
    REG_WRITE(EST_CTL1, value);
    __asm__ volatile("memw" ::: "memory");
}

/* The S3 ROM uses ordered 32-bit loads from the FE register block. */
static inline __attribute__((always_inline)) uint32_t estimator_read(uint32_t address)
{
    return REG_READ(address);
}

/* A successful RX request requires two real trigger edges and a return to
 * idle. Bound both transitions, unlike the calibration ROM's polling loop.
 * A missing clock or stuck DONE must not produce apparently valid frames.
 * This cold check never contributes data to the DSP or the capture stats. */
static bool wait_estimator(bool done)
{
    const uint32_t start = cycles();
    do {
        if (((estimator_read(EST_STATUS) & EST_DONE) != 0u) == done)
            return true;
    } while (cycles() - start < CPU_HZ / 10000u);
    return false;
}

static bool probe_estimator(void)
{
    for (unsigned k = 0; k < 2u; ++k) {
        if (!wait_estimator(false)) return false;
        control(estimator | 2u);
        const bool completed = wait_estimator(true);
        control(estimator);
        if (!completed) return false;
    }
    return wait_estimator(false);
}

/* Run only after reading a completed IQ window and lowering its trigger.
 * The gain table includes analog DC corrections. Index updates hold the
 * force level. Mark the next two acquisitions for phase continuity while
 * RF/DC settles, without changing a deadline or dropping an IQ slot. */
#if CB13_BENCH_IQ
static inline __attribute__((always_inline)) void gain_observe(int32_t i,int32_t q)
{
    if(!dsp.gain_auto)return;
    const uint32_t ai=i<0?(uint32_t)-i:(uint32_t)i;
    const uint32_t aq=q<0?(uint32_t)-q:(uint32_t)q;
    const uint32_t peak=ai>aq?ai:aq;
    if(peak>dsp.gain_peak)dsp.gain_peak=peak;
    if(peak>=GAIN_SCALE*8100u/8192u)++dsp.gain_rails;else dsp.gain_rails=0;
    int step=0;
    if(dsp.gain_rails>=4u)step=-6;
    else if(++dsp.gain_count>=1024u) {
        if(dsp.gain_peak>GAIN_SCALE*3u/4u)step=-3;
        else if(dsp.gain_peak>GAIN_SCALE/2u)step=-1;
        else if(dsp.gain_peak<GAIN_SCALE*5u/32u)step=1;
    } else return;
    dsp.gain_rails=0;dsp.gain_count=0;dsp.gain_peak=0;
    if(step) {
        int selected=(int)e32_radio_rx_gain_index()+step;
        if(selected<0)selected=0;
        if(selected>(int)e32_radio_rx_gain_maximum())selected=(int)e32_radio_rx_gain_maximum();
        if(e32_radio_rx_gain_update((unsigned)selected)) {
            ++stats.gain_updates;
            dsp.gain_settle_left=2u;
        }
    }
}
#endif

/* rom_dc_iq_est uses 8 * (EST_POWER / N) minus the squared DC magnitude.
 * EST_POWER measures sum(ADC-I squared + ADC-Q squared)/8 across the full
 * native window. It does not cancel an out-of-band component like the
 * complex window mean. Input Q8 matches the square of a Q4 mean unit. */
static inline __attribute__((always_inline)) void gain_observe_power(uint32_t power)
{
    if(!dsp.gain_auto)return;
    const uint32_t rails=GAIN_SCALE*8100u/8192u;
    const uint32_t high=GAIN_SCALE*3u/4u;
    const uint32_t half=GAIN_SCALE/2u;
    const uint32_t low=GAIN_SCALE*5u/32u;
    if(power>dsp.gain_peak)dsp.gain_peak=power;
    if(power>=rails*rails)++dsp.gain_rails;else dsp.gain_rails=0;
    int step=0;
    if(dsp.gain_rails>=4u)step=-6;
    else if(++dsp.gain_count>=1024u) {
        if(dsp.gain_peak>high*high)step=-3;
        else if(dsp.gain_peak>half*half)step=-1;
        else if(dsp.gain_peak<low*low)step=1;
    } else return;
    dsp.gain_rails=0;dsp.gain_count=0;dsp.gain_peak=0;
    if(step) {
        int selected=(int)e32_radio_rx_gain_index()+step;
        if(selected<0)selected=0;
        if(selected>(int)e32_radio_rx_gain_maximum())selected=(int)e32_radio_rx_gain_maximum();
        if(e32_radio_rx_gain_update((unsigned)selected)) {
            ++stats.gain_updates;
            dsp.gain_settle_left=2u;
        }
    }
}

static void tables(void)
{
    for (unsigned k = 0; k < 256; ++k) reciprocals[k] = (1u << 24) / (256u + k);
    for (unsigned k = 0; k <= 256; ++k)
        angles[k] = (uint16_t)(atanf(k / 256.0f) * (32768.0f / 3.14159265358979323846f) + 0.5f);
}

static int32_t IRAM_ATTR discriminate(int32_t i, int32_t q, int32_t pi, int32_t pq)
{
    int32_t dot = i * pi + q * pq, cross = q * pi - i * pq;
    uint32_t a = dot < 0 ? -dot : dot, b = cross < 0 ? -cross : cross;
    uint32_t large = a >= b ? a : b, small = a >= b ? b : a;
    if (!large) return 0;
    /* Xtensa LX7 has a native NSAU instruction; large is nonzero here. */
    uint32_t shift = (uint32_t)__builtin_clz(large), normalized = large << shift;
    uint32_t ratio = (((small << shift) >> 16) * reciprocals[(normalized >> 23) - 256]) >> 23;
    int32_t angle = angles[ratio > 256 ? 256 : ratio];
    if (b > a) angle = 16384 - angle;
    if (dot < 0) angle = 32768 - angle;
    return cross < 0 ? -angle : angle;
}

static inline __attribute__((always_inline)) int32_t halfband(const int32_t *n)
{
    return 78 * (n[0] + n[-18]) - 265 * (n[-2] + n[-16]) +
           640 * (n[-4] + n[-14]) - 1467 * (n[-6] + n[-12]) +
           5110 * (n[-8] + n[-10]) + 8192 * n[-9];
}

static int32_t IRAM_ATTR filter(void)
{
    const int32_t *n = dsp.history + dsp.history_index + 128u;
    if (!dsp.coefficients) return halfband(n);
    const int32_t *oldest = n - (dsp.taps - 1u);
    int32_t result = 0;
    for (unsigned k = 0; k < dsp.half; ++k)
        result += dsp.coefficients[k] * (*oldest++ + *n--);
    return result + dsp.coefficients[dsp.half] * *n;
}

static void IRAM_ATTR base_sample(int32_t mpx, bool valid, int32_t ci, int32_t cq,
                                 int32_t scale, e32_rx_emit_cb_t emit, void *user)
{
    if (!dsp.phase) dsp.bad_group = false;
    if (!valid) dsp.bad_group = true;
    dsp.history_index = (dsp.history_index + 1u) & 127u;
    dsp.history[dsp.history_index] = mpx;
    dsp.history[dsp.history_index + 128u] = mpx;
    if (dsp.history_valid < dsp.taps) ++dsp.history_valid;
    if (++dsp.phase != dsp.decimation) return;
    dsp.phase = 0;
    const bool group_valid = !dsp.bad_group && dsp.history_valid == dsp.taps;
    const int32_t filtered = group_valid ? filter() >> 14 : 0;
    if (valid && (dsp.index & 7u) == 0u) {
        int32_t mag = (ci < 0 ? -ci : ci) + (cq < 0 ? -cq : cq);
        if (mag > 30000) mag = 30000;
        dsp.signal_q4 += mag - (dsp.signal_q4 >> 4);
    }
    const uint16_t strength = (uint16_t)(dsp.signal_q4 >> 4);
    if (dsp.pcm) {
        /* At 240 kHz I/Q, 75 kHz deviation gives 20480 phase units.
         * Convert to Q14 before decoding on the next, non-FIR slot. */
        const int32_t mpx_q14 = (filtered * 3277 + 2048) >> 12;
        if (mpx_q14 < -16383 || mpx_q14 > 16383) ++stats.pcm_clipped;
        dsp.pcm_mpx = mpx_q14 < -16383 ? -16383 : mpx_q14 > 16383 ? 16383 : mpx_q14;
        dsp.pcm_strength = strength;
        dsp.pcm_valid = group_valid;
        dsp.pcm_pending = true;
    } else {
        uint8_t sample = 0x80;
        if (group_valid) {
            int32_t value = (filtered * scale + 32768) >> 16;
            if (value < -127 || value > 127) ++stats.pcm_clipped;
            if (value < -127) value = -127;
            if (value > 127) value = 127;
            sample = (uint8_t)value;
        }
        emit(dsp.index, sample, strength, user);
    }
    ++dsp.index;
    ++stats.samples;
    if (!group_valid) ++stats.invalid;
}

static void IRAM_ATTR process_slot(int32_t i, int32_t q, bool acquired, bool gain_settle,
                                  int32_t scale, e32_rx_emit_cb_t emit, void *user)
{
    if (dsp.pcm_pending) {
        dsp.pcm_pending = false;
        e32_rx_pcm_sample(dsp.pcm_mpx, dsp.pcm_valid, dsp.pcm_strength);
    }
    int32_t ci = 0, cq = 0;
    bool valid = false;
    if (acquired) {
        dsp.dc_i += (i * 65536 - dsp.dc_i) >> 12;
        dsp.dc_q += (q * 65536 - dsp.dc_q) >> 12;
        ci = i - (dsp.dc_i >> 16); cq = q - (dsp.dc_q >> 16);
        if (dsp.previous) {
            /* The flag belongs to this acquisition, not to the gain state
             * at processing time: acquisition N is already pending when
             * its successor's gain is changed. Keep N intact; hold only
             * N+1 and N+2. Refresh old_i/q below even during this hold. */
            int32_t value;
            if(gain_settle) {
                value=dsp.last_phase;
                ++stats.gain_held_slots;
            } else {
                value=discriminate(ci,cq,dsp.old_i,dsp.old_q);
                dsp.last_phase=value;
            }
            if (value < dsp.phase_min) dsp.phase_min = value;
            if (value > dsp.phase_max) dsp.phase_max = value;
            if (++dsp.phase_measure_count == 4096u) {
                dsp.reported_min = dsp.phase_min; dsp.reported_max = dsp.phase_max;
                dsp.phase_min = 32767; dsp.phase_max = -32768;
                dsp.phase_measure_count = 0;
            }
            int32_t corrected = value;
#if E32_RX_CIRCULAR_FM
            int32_t residual = value - (dsp.frequency_dc >> 12);
            if (residual > 32767) { corrected -= 65536; ++stats.fm_unwraps; }
            else if (residual < -32768) { corrected += 65536; ++stats.fm_unwraps; }
#endif
            dsp.frequency_dc += (corrected * 4096 - dsp.frequency_dc) >> 13;
            dsp.mpx = corrected - (dsp.frequency_dc >> 12);
#if E32_RX_CIRCULAR_FM
            if (dsp.frequency_dc >= 134217728) dsp.frequency_dc -= 268435456;
            else if (dsp.frequency_dc < -134217728) dsp.frequency_dc += 268435456;
#endif
            valid = true;
        }
        dsp.old_i = ci; dsp.old_q = cq; dsp.previous = true;
    } else dsp.previous = false;
    base_sample(dsp.mpx, valid, ci, cq, scale, emit, user);
}

static esp_err_t start_receive(uint32_t carrier_hz, int32_t fine_hz,
                               unsigned profile, bool pcm)
{
    if (profile > 2u) return ESP_ERR_INVALID_ARG;
    e32_rx_stop();
    memset(&stats, 0, sizeof(stats)); memset(&dsp, 0, sizeof(dsp));
#if CB13_BENCH_IQ
    bench_iq_count = bench_iq_next = 0;
    dsp.gain_power=bench_power_agc_enabled;
#endif
    const unsigned capture_profile = pcm ? 0u : profile;
    dsp.pcm = pcm;
    dsp.iq_rate = capture_profile ? 192000u : E32_RX_NATIVE_HQ_IQ_HZ;
    dsp.period = CPU_HZ / dsp.iq_rate;
    dsp.period_remainder = CPU_HZ % dsp.iq_rate;
    dsp.decimation = capture_profile == 2u ? 4u : 2u;
    dsp.half = capture_profile ? 15u : 9u; dsp.taps = dsp.half * 2u + 1u;
    dsp.coefficients = capture_profile == 1u ? robust : capture_profile == 2u ? mono : NULL;
    dsp.phase_min = 32767; dsp.phase_max = -32768;
    tables();
    if (pcm) {
        e32_rx_pcm_prepare(profile, discriminate);
#if E32_V4_RX_COMPENSATION
        e32_rx_pcm_select_compensation(profile, carrier_hz);
#endif
    }
    esp_err_t result = e32_radio_receive(carrier_hz, fine_hz);
    if (result != ESP_OK) return result;
    dsp.gain_auto=e32_radio_rx_gain_automatic();
    wifi_promiscuous_filter_t quiet = {.filter_mask = 0};
    quiet_saved = esp_wifi_get_promiscuous_filter(&quiet_filter) == ESP_OK &&
                  esp_wifi_set_promiscuous_filter(&quiet) == ESP_OK;
    /* RX clocks, PBUS and gain are owned by e32_radio_receive. Only force
     * the estimator's documented SRAM power bits here. In particular the
     * Classic ADC force sequence does not apply to the S3. */
    const uint32_t fe_ctrl = REG_READ(FE_GEN_CTRL);
    saved_est_power = fe_ctrl & EST_POWER_MASK;
    REG_WRITE(FE_GEN_CTRL, (fe_ctrl & ~EST_POWER_MASK) | FE_IQ_EST_FORCE_PU);
    __asm__ volatile("memw":::"memory");
    esp_rom_delay_us(2);
    saved_ctl0 = REG_READ(EST_CTL0);
    saved_ctl1 = REG_READ(EST_CTL1);
    estimator_owned = true;
    control(saved_ctl1 & ~2u); esp_rom_delay_us(1);
    control(saved_ctl1 & ~3u);
    REG_WRITE(EST_CTL0, (saved_ctl0 & 0xf3ffffffu) | 0x04000000u);
#if CB13_BENCH_IQ
    const unsigned capture_window=bench_window;
#else
    const unsigned capture_window=IQ_WINDOW;
#endif
    estimator = (saved_ctl1 & ~(0x00180000u | EST_COUNT_MASK | 3u)) |
                0x00100000u | ((capture_window - 1u) << 2) | 1u;
    control(estimator);
    esp_rom_delay_us(1);
    if (!probe_estimator()) {
        e32_rx_stop();
        return ESP_ERR_TIMEOUT;
    }
    stats.iq_window_samples = capture_window;
    stats.iq_rate_hz = dsp.iq_rate; stats.source_rate_hz = SOURCE_RATE;
    active = true;
    return ESP_OK;
}

esp_err_t e32_rx_start(uint32_t carrier_hz, int32_t fine_hz, unsigned profile)
{
    return start_receive(carrier_hz, fine_hz, profile, false);
}

esp_err_t e32_rx_start_pcm(uint32_t carrier_hz, int32_t fine_hz, unsigned profile)
{
    return start_receive(carrier_hz, fine_hz, profile, true);
}

void e32_rx_stop(void)
{
    active = false;
    if (estimator_owned) {
        control(REG_READ(EST_CTL1) & ~2u); esp_rom_delay_us(1);
        control(REG_READ(EST_CTL1) & ~1u);
        REG_WRITE(EST_CTL0, saved_ctl0); control(saved_ctl1);
        REG_WRITE(FE_GEN_CTRL, (REG_READ(FE_GEN_CTRL) & ~EST_POWER_MASK) | saved_est_power);
        __asm__ volatile("memw":::"memory");
        estimator_owned = false;
    }
    if (quiet_saved) {
        (void)esp_wifi_set_promiscuous_filter(&quiet_filter);
        quiet_saved = false;
    }
}

static void IRAM_ATTR run_receive(e32_rx_emit_cb_t emit, e32_rx_pump_cb_t pump, void *user)
{
    const int32_t scale = (128u * dsp.iq_rate + 37500u) / 75000u;
    int32_t pending_i = 0, pending_q = 0;
    bool have_pending = false, pending_valid = false, pending_gain_settle = false;
#if CB13_BENCH_IQ
    const unsigned sum_shift=bench_window_shift;
#else
    const unsigned sum_shift=IQ_SUM_SHIFT;
#endif
    const unsigned power_shift=13u-sum_shift;
    uint32_t pending_power=0;
    /* The dual-core runtime parks the peer CPU before masking local
     * interrupts. Everything below is internal-memory DSP and MMIO only. */
    const uint32_t stream_token = e32_stream_enter();
    uint32_t deadline = cycles() + dsp.period;
    dsp.period_fraction=dsp.period_remainder;
    while (active) {
#if E32_RX_PROFILE
        uint32_t pump_start = cycles();
#endif
        if (!pump(user)) break;
#if E32_RX_PROFILE
        uint32_t pump_cycles = cycles() - pump_start;
#endif
        uint32_t now;
        do { now = cycles(); } while ((int32_t)(now - deadline) < 0);
        uint32_t late = now - deadline;
        if (late > stats.max_late_cycles) stats.max_late_cycles = late;
        if (late > dsp.period / 4u) ++stats.late_slots;
        if (late >= dsp.period) {
            ++stats.overruns;
            if (have_pending) {
                process_slot(pending_i,pending_q,pending_valid,pending_gain_settle,scale,emit,user);
                have_pending = false;
            }
            do {
                process_slot(0,0,false,false,scale,emit,user);
                ++stats.skipped;
                deadline += dsp.period;
                dsp.period_fraction += dsp.period_remainder;
                if(dsp.period_fraction>=dsp.iq_rate) {
                    dsp.period_fraction-=dsp.iq_rate;++deadline;
                }
            } while ((int32_t)(now - deadline) >= (int32_t)dsp.period);
        }
        const uint32_t work_start = cycles();
        control(estimator | 2u);
        if (have_pending)
            process_slot(pending_i,pending_q,pending_valid,pending_gain_settle,scale,emit,user);
        uint32_t status;
        do {
            status = estimator_read(EST_STATUS);
            if (status & EST_DONE) break;
        } while (cycles() - work_start < dsp.period);
        pending_valid = (status & EST_DONE) != 0;
        pending_gain_settle=false;
        if (pending_valid) {
            /* S3 rom_dc_iq_est uses raw>>6 then /N. For N64,
             * raw>>8 retains four fractional bits in that native DC scale.
             * Preserve native Q pending RF polarity calibration. */
            pending_i = (int32_t)estimator_read(EST_I) >> sum_shift;
            pending_q = (int32_t)estimator_read(EST_Q) >> sum_shift;
            /* Read before lowering this window's trigger, so energy and
             * signed I/Q refer to the same completed acquisition. */
            const uint32_t raw_power=estimator_read(EST_POWER);
#if CB13_BENCH_IQ
            stats.bench_power_sum_raw+=raw_power;
            if(raw_power>stats.bench_power_max_raw)stats.bench_power_max_raw=raw_power;
#endif
            pending_power=raw_power>(UINT32_MAX>>power_shift)?UINT32_MAX:raw_power<<power_shift;
            /* Consume pre-existing settling state before gain_observe can
             * arm a new transition at the end of this acquisition. */
            pending_gain_settle=dsp.gain_settle_left!=0u;
            if(pending_gain_settle)--dsp.gain_settle_left;
            /* The unsigned range test is equivalent to both signed bounds
             * for every int32 input, including abnormal register values.
             * The common legal-input path uses one branch per axis. */
            if ((uint32_t)pending_i+15000u>30000u)
                pending_i=pending_i<0?-15000:15000;
            if ((uint32_t)pending_q+15000u>30000u)
                pending_q=pending_q<0?-15000:15000;
#if CB13_BENCH_IQ
            /* Last valid native IQ, before its next-slot DC/FM processing.
             * No copy, allocation, lock or serial call in this hot path. */
            const uint32_t slot = bench_iq_next;
            bench_iq[slot][0] = (int16_t)pending_i;
            bench_iq[slot][1] = (int16_t)pending_q;
            bench_iq_next = (slot + 1u) & (BENCH_IQ_PAIRS - 1u);
            if (bench_iq_count < BENCH_IQ_PAIRS) ++bench_iq_count;
#endif
            if ((stats.captured & 255u) == 0u) {
                uint32_t ai = (pending_i < 0 ? -pending_i : pending_i) >> 4;
                uint32_t aq = (pending_q < 0 ? -pending_q : pending_q) >> 4;
                if (ai > stats.peak) stats.peak = ai;
                if (aq > stats.peak) stats.peak = aq;
            }
            ++stats.captured;
        } else ++stats.timeouts;
        control(estimator);
#if E32_RX_PROFILE
        if (estimator_read(EST_STATUS) & EST_DONE) ++stats.clear_still_high;
#else
        /* Spread this non-control readback away from the256-IQ frame edge.
         * The trigger's ordered MMIO clear itself still happens every IQ. */
        if ((stats.captured & 255u)==128u && (estimator_read(EST_STATUS)&EST_DONE))
            ++stats.clear_still_high;
#endif
        /* A switching transient must not trigger another gain decision. */
        if(pending_valid&&!pending_gain_settle) {
#if CB13_BENCH_IQ
            if(!dsp.gain_power)gain_observe(pending_i,pending_q);
            else
#endif
            gain_observe_power(pending_power);
        }
        have_pending = true;
#if E32_RX_PROFILE
        uint32_t elapsed = cycles() - work_start + pump_cycles;
        stats.read_cycles += elapsed;
        ++stats.profiled_iq; ++stats.read_calls;
        if (elapsed > stats.max_read_cycles) stats.max_read_cycles = elapsed;
#endif
        deadline += dsp.period;
        dsp.period_fraction += dsp.period_remainder;
        if(dsp.period_fraction>=dsp.iq_rate) {
            dsp.period_fraction-=dsp.iq_rate;++deadline;
        }
    }
    control(estimator);
#if CB13_BENCH_IQ
    /* Read only once after capture, while the hardware still has its live
     * RX setup and the peer remains parked. No per-IQ transport or cost. */
    /* S3 gain command and observed index from phy_force_rx_gain_trig and
     * ram_iq_est_enable. Save the RX clock word rather than any RF dump. */
    stats.bench_gain_word=REG_READ(0x6001c02cu);
    stats.bench_pbus_word=REG_READ(DR_REG_FE_BASE + 0x104u);
    stats.bench_bb_word=REG_READ(0x6001c08cu);
    stats.bench_iq_word=REG_READ(EST_CTL1);
    stats.bench_adc_word=REG_READ(DR_REG_FE_BASE + 0x110u);
    stats.bench_debug_word=REG_READ(EST_STATUS);
    stats.bench_mode_word=REG_READ(EST_CTL0);
#endif
    e32_stream_leave(stream_token);
}

void e32_rx_run(e32_rx_emit_cb_t emit, e32_rx_pump_cb_t pump, void *user)
{
    if (active && !dsp.pcm && emit && pump) run_receive(emit, pump, user);
}

void e32_rx_run_pcm(uint8_t *frame, e32_rx_pcm_commit_cb_t commit,
                    e32_rx_pump_cb_t pump, void *user)
{
    if (!active || !dsp.pcm || !frame || !commit || !pump) return;
    e32_rx_pcm_set_sink(frame, commit, user);
    run_receive(NULL, pump, user);
}

void e32_rx_get_stats(e32_rx_stats_t *result)
{
    if (!result) return;
    *result = stats;
    result->mean_cycles_per_iq = stats.profiled_iq ?
        (uint32_t)(stats.read_cycles / stats.profiled_iq) : 0;
    result->frequency_hz = (int32_t)((int64_t)(dsp.frequency_dc >> 12) * dsp.iq_rate / 65536);
    result->dc_i_adc = (dsp.dc_i >> 16) / 16;
    result->dc_q_adc = (dsp.dc_q >> 16) / 16;
    result->discriminator_min_hz = (int32_t)((int64_t)dsp.reported_min * dsp.iq_rate / 65536);
    result->discriminator_max_hz = (int32_t)((int64_t)dsp.reported_max * dsp.iq_rate / 65536);
    result->gain_index=e32_radio_rx_gain_index();
    result->gain_maximum=e32_radio_rx_gain_maximum();
#if CB13_BENCH_IQ
    if(stats.captured&&stats.iq_window_samples) {
        const uint64_t samples=(uint64_t)stats.captured*stats.iq_window_samples;
        result->bench_power_mean_adc2=(uint32_t)(stats.bench_power_sum_raw*8u/samples);
        result->bench_power_max_adc2=(uint32_t)((uint64_t)stats.bench_power_max_raw*8u/stats.iq_window_samples);
    }
#endif
}

#if CB13_BENCH_IQ
void e32_rx_bench_power_agc(bool enabled)
{
    bench_power_agc_enabled=enabled;
}

bool e32_rx_bench_window(unsigned n)
{
    if(active)return false;
    unsigned shift;
    if(n==32u)shift=7u;
    else if(n==64u)shift=8u;
    else if(n==128u)shift=9u;
    else return false;
    bench_window=n;
    bench_window_shift=shift;
    return true;
}

esp_err_t IRAM_ATTR e32_rx_bench_timing(e32_rx_bench_timing_t out[4])
{
    if(!out)return ESP_ERR_INVALID_ARG;
    if(!active||!estimator_owned)return ESP_ERR_INVALID_STATE;
    uint32_t totals[4]={0,0,0,0};
    memset(out,0,4u*sizeof(*out));
    const uint32_t timeout=CPU_HZ/10000u;
    const uint32_t token=e32_stream_enter();
    unsigned n=32u;
    for(unsigned entry=0;entry<4u;++entry,n<<=1) {
        const uint32_t word=(estimator&~EST_COUNT_MASK)|((n-1u)<<2);
        out[entry].n=n;
        out[entry].min_cycles=UINT32_MAX;
        for(unsigned attempt=0;attempt<102u;++attempt) {
            control(word);
            /* A new edge must start a new window. This untimed clear
             * check prevents a stale DONE from shortening the result. */
            const uint32_t clear_start=cycles();
            uint32_t status;
            do {
                status=estimator_read(EST_STATUS);
                if(!(status&EST_DONE))break;
            } while(cycles()-clear_start<timeout);
            bool completed=false;
            uint32_t elapsed=0;
            if(!(status&EST_DONE)) {
                control(word|2u);
                const uint32_t start=cycles();
                do {
                    status=estimator_read(EST_STATUS);
                    elapsed=cycles()-start;
                    if(status&EST_DONE) {completed=true;break;}
                } while(elapsed<timeout);
            }
            control(word);
            if(attempt<2u)continue;
            if(!completed) {++out[entry].timeouts;continue;}
            if(elapsed<out[entry].min_cycles)out[entry].min_cycles=elapsed;
            if(elapsed>out[entry].max_cycles)out[entry].max_cycles=elapsed;
            totals[entry]+=elapsed;
        }
    }
    control(estimator);
    e32_stream_leave(token);
    for(unsigned entry=0;entry<4u;++entry) {
        const unsigned completed=100u-out[entry].timeouts;
        if(completed)out[entry].mean_cycles=totals[entry]/completed;
        else out[entry].min_cycles=0u;
    }
    return ESP_OK;
}

const int16_t *e32_rx_bench_iq(uint32_t *count, uint32_t *next)
{
    if (count) *count = bench_iq_count;
    if (next) *next = bench_iq_next;
    return &bench_iq[0][0];
}
#endif
