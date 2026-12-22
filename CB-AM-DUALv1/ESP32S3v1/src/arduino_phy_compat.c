/* SPDX-License-Identifier: GPL-3.0-or-later
 * ESP32-S3 private PHY adapter, Arduino-ESP32 3.3.12 / IDF 5.5.5.
 * SDK ld/libphy.a SHA-256 038ac2bc37dc297e295811bc095d2b360a49aa0dddaa51ccb4b60ce2d1b2b73f.
 * ROM names are supplied by esp32s3.rom.ld. The application owns the radio
 * exclusively in WIFI_MODE_NULL. All these calls run outside streaming.
 */
#include "e32_radio.h"
#include "esp_idf_version.h"
#include "esp_rom_sys.h"
#include "sdkconfig.h"

#if !CONFIG_IDF_TARGET_ESP32S3 || ESP_IDF_VERSION != ESP_IDF_VERSION_VAL(5,5,5)
#error "Select ESP32S3 Dev Module with Arduino-ESP32 3.3.12 (IDF 5.5.5)"
#endif

extern void set_chanfreq(uint16_t mhz, int8_t secondary);
extern void phy_set_freq(uint16_t mhz, int16_t offset_khz);
extern void stop_tx_tone(unsigned tone);
extern void rom_pbus_workmode(void);
extern void rom_pbus_xpd_tx_off(void);
extern void rom_pbus_xpd_rx_on(unsigned mode);
extern void rom_pbus_xpd_rx_off(void);
extern void rom_set_rxclk_en(unsigned enabled);
extern void rom_rx_gain_force(unsigned enabled, unsigned index);
extern void rom_enable_agc(void);

/* set_chanfreq converts MHz to a channel and runs chip_v7_set_chan,
 * including its per-channel gain-memory and BB setup. */
void e32_s3_select_channel(uint16_t reference_mhz)
{
    set_chanfreq(reference_mhz, 0);
}

/* In the S3 archive phy_set_freq supplies the crystal selection from
 * phy_param[243]. rfpll_set_freq forms 4*(1000*MHz + signed kHz), and
 * set_rfpll_freq writes the SDM, restarts calibration, waits and adjusts
 * the PLL capacitor. No manual I2C overrides are needed here. */
void e32_s3_set_pll(uint32_t khz)
{
    phy_set_freq((uint16_t)(khz / 1000u), (int16_t)(khz % 1000u));
}

void e32_s3_rx_enable(void)
{
    stop_tx_tone(0);  /* Disable all three S3 tone gates. */
    rom_pbus_workmode();
    rom_pbus_xpd_tx_off();
    rom_pbus_xpd_rx_on(1);
    rom_set_rxclk_en(1);
    esp_rom_delay_us(3000);
    rom_rx_gain_force(0, 0);
    rom_enable_agc();
}

void e32_s3_hold_gain(unsigned index)
{
    rom_rx_gain_force(0, index);
    esp_rom_delay_us(2);
    rom_rx_gain_force(1, index);
}

void e32_s3_phy_idle(void)
{
    stop_tx_tone(0);
    rom_pbus_xpd_tx_off();
    rom_rx_gain_force(0, 0);
    /* The S3 RX_ON argument selects PBUS mode. RX_ON(0) still enables
     * the analog stages, so use the dedicated RX_OFF function. */
    rom_pbus_xpd_rx_off();
    rom_set_rxclk_en(0);
}
