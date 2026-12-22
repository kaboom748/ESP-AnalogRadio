/* SPDX-License-Identifier: GPL-3.0-or-later
 * ESP32-S3 port of CB FM Stereo V16. PHY initialization derived from the
 * ESPARGOS ESP-SDR and ESPsoup contributors / Peter Holzhauser (2026).
 */
#include "e32_radio.h"
#include "e32_nco_center.h"
#include "esp_event.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/soc.h"

#if !CONFIG_IDF_TARGET_ESP32S3
#error "This PHY adapter requires ESP32-S3"
#endif

/* S3 libphy.a set_rx_gain_table caps the last Wi-Fi index at 82 and
 * writes it to bits 14:8. S3 ROM rom_rx_gain_force programs the index
 * at 31:24 and force at 23 in the same word. */
#define S3_RX_GAIN_REG 0x6001c02cu
#define S3_RX_GAIN_FORCE (1u << 23)
#define S3_MAX_WIFI_GAIN_INDEX 82u

static bool initialized;
static uint32_t frequency;
static int gain_override = -1;
static DRAM_ATTR bool gain_automatic;
static DRAM_ATTR uint8_t gain_index, gain_maximum;
#if CB13_BENCH_IQ
static bool bench_hardware_agc, bench_reinitialize;
static uint32_t bench_if_hz;
#endif

void e32_radio_set_rx_gain(int index) { gain_override = index; }
bool e32_radio_rx_gain_automatic(void) { return gain_automatic; }
unsigned e32_radio_rx_gain_index(void) { return gain_index; }
unsigned e32_radio_rx_gain_maximum(void) { return gain_maximum; }

bool e32_radio_rx_gain_update(unsigned index)
{
    if (!gain_automatic) return false;
    if (index > gain_maximum) index = gain_maximum;
    if (index == gain_index) return false;
    /* The initial gain is already held. Change only its index in one
     * ordered access while the streaming runtime has exclusive ownership. */
    uint32_t word = REG_READ(S3_RX_GAIN_REG);
    REG_WRITE(S3_RX_GAIN_REG, (word & 0x00ffffffu) | (index << 24) | S3_RX_GAIN_FORCE);
    __asm__ volatile("memw" ::: "memory");
    gain_index = (uint8_t)index;
    return true;
}

esp_err_t e32_radio_init(void)
{
    if (initialized) return ESP_OK;
    /* A corrupt or incompatible NVS partition must be reported intact. */
    esp_err_t e = nvs_flash_init();
    if (e != ESP_OK) return e;
    e = esp_event_loop_create_default();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) return e;
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.static_rx_buf_num = 4;
    cfg.ampdu_rx_enable = 0;
    cfg.ampdu_tx_enable = 0;
    cfg.nvs_enable = 0;
    if ((e = esp_wifi_init(&cfg)) != ESP_OK) return e;
    if ((e = esp_wifi_set_storage(WIFI_STORAGE_RAM)) != ESP_OK ||
        (e = esp_wifi_set_mode(WIFI_MODE_NULL)) != ESP_OK ||
        (e = esp_wifi_start()) != ESP_OK) {
        esp_wifi_deinit();
        return e;
    }
    if ((e = esp_wifi_set_ps(WIFI_PS_NONE)) != ESP_OK ||
        (e = esp_wifi_set_promiscuous(true)) != ESP_OK ||
        (e = esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE)) != ESP_OK) {
        esp_wifi_stop();
        esp_wifi_deinit();
        return e;
    }
    initialized = true;
    return ESP_OK;
}

static uint16_t reference_mhz(uint32_t hz)
{
    if (hz <= 2412000000u) return 2412;
    if (hz >= 2478000000u) return 2484;
    unsigned channel = 1u + (hz - 2412000000u + 2500000u) / 5000000u;
    if (channel > 13u) channel = 13u;
    return (uint16_t)(2407u + 5u * channel);
}

esp_err_t e32_radio_tune(uint32_t carrier_hz)
{
    if (carrier_hz < 2400950000u || carrier_hz > 2482550000u)
        return ESP_ERR_INVALID_ARG;
    esp_err_t e = e32_radio_init();
    if (e != ESP_OK) return e;
    /* Use the SDK's own gain/DC tables and channel setup. Replacing the
     * classic PHY dispatcher or forcing its cache flags is unsafe on S3. */
    e32_s3_select_channel(reference_mhz(carrier_hz));
    return e32_radio_set_frequency_only(carrier_hz);
}

esp_err_t e32_radio_set_frequency_only(uint32_t carrier_hz)
{
    if (!initialized) return ESP_ERR_INVALID_STATE;
    if (carrier_hz < E32_TX_MIN_LO_HZ || carrier_hz > 2482550000u)
        return ESP_ERR_INVALID_ARG;
    const uint32_t khz = (carrier_hz + 500u) / 1000u;
    e32_s3_set_pll(khz);
    frequency = khz * 1000u;
    return ESP_OK;
}

uint32_t e32_radio_frequency_hz(void) { return frequency; }

esp_err_t e32_radio_receive(uint32_t carrier_hz, int32_t fine_hz)
{
    if (carrier_hz < 2401000000u || carrier_hz > 2482500000u ||
        fine_hz < -50000 || fine_hz > 50000) return ESP_ERR_INVALID_ARG;
    const uint32_t requested = (uint32_t)((int64_t)carrier_hz + fine_hz);
    esp_err_t e = e32_radio_tune(requested);
    if (e != ESP_OK) return e;
#if CB13_BENCH_IQ
    if (bench_reinitialize) e32_s3_select_channel(reference_mhz(requested));
    if (bench_reinitialize || bench_if_hz) {
        e = e32_radio_set_frequency_only(requested - bench_if_hz);
        if (e != ESP_OK) { e32_radio_idle(); return e; }
    }
#endif
    e32_s3_rx_enable();
    const unsigned maximum = (REG_READ(S3_RX_GAIN_REG) >> 8) & 127u;
    if (!maximum || maximum > S3_MAX_WIFI_GAIN_INDEX) {
        e32_radio_idle();
        return ESP_ERR_INVALID_STATE;
    }
    gain_maximum = (uint8_t)maximum;
    gain_automatic = gain_override < 0;
    unsigned selected = gain_automatic ? 40u : (unsigned)gain_override;
    if (selected > maximum) selected = maximum;
    gain_index = (uint8_t)selected;
#if CB13_BENCH_IQ
    if (bench_hardware_agc) {
        gain_automatic = false;
        gain_index = 0;
    } else
#endif
    {
        e32_s3_hold_gain(selected);
    }
    vTaskDelay(pdMS_TO_TICKS(20));
    return ESP_OK;
}

void e32_radio_idle(void)
{
    if (!initialized) return;
    gain_automatic = false;
    e32_s3_phy_idle();
}

#if CB13_BENCH_IQ
void e32_radio_bench_reinitialize(bool enabled) { bench_reinitialize = enabled; }
void e32_radio_bench_hardware_agc(bool enabled) { bench_hardware_agc = enabled; }
bool e32_radio_bench_if(unsigned hz)
{
    if (hz != 0u && hz != 192000u && hz != 240000u && hz != 312500u) return false;
    bench_if_hz = hz;
    return true;
}

/* The classic bench decoder depends on ESP32-specific I2C selectors and
 * table packing. Never report guessed calibration data for the S3. */
bool e32_radio_bench_gain_code(unsigned index, uint16_t *code)
{
    (void)index;
    (void)code;
    return false;
}

esp_err_t e32_radio_bench_readback(e32_radio_bench_readback_t *readback)
{
    return readback ? ESP_ERR_NOT_SUPPORTED : ESP_ERR_INVALID_ARG;
}
#endif
