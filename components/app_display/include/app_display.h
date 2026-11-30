// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_gsp_esp_lcd.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Initialize the BSP display and optional touch; fill non-NULL out_config.
 * Call once at boot before GSP; hardware ownership and timing: ../README.md.
 * Returns ESP_OK or an initialization error; output unchanged on failure. */
esp_err_t app_display_init(esp_gsp_esp_lcd_config_t *out_config);

/**
 * Set CO5300 panel brightness (0-100%).
 * Callers must serialize with GSP (before esp_gsp_esp_lcd_start() or while paused).
 */
esp_err_t app_display_set_brightness(uint8_t brightness_percent);

/**
 * Enter or exit CO5300 Sleep-In/Out (0x10/0x11) without triggering Deep Standby.
 * Callers must serialize with GSP (while paused via esp_gsp_esp_lcd_pause()).
 */
esp_err_t app_display_set_sleep(bool sleep, uint8_t wake_brightness_percent);

#ifdef __cplusplus
}
#endif
