// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "app_agy_ui.h"
#include "esp_err.h"
#include "esp_gsp.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Initialize power management: load NVS brightness/mode, configure DFS,
 * disable unused rails/LED, and probe the BQ27220 battery fuel gauge.
 */
esp_err_t app_agy_power_init(void);

/** Return the persisted initial brightness percentage (10-100) for pre-GSP panel setup. */
uint8_t app_agy_power_get_initial_brightness(void);

/** Start the background power/battery/display-sleep state-machine task. */
esp_err_t app_agy_power_start(esp_gsp_handle_t ui, app_agy_ui_handle_t ui_ctrl);

/** ISR-safe: record touch activity and wake the power task from sleep/dim. */
void app_agy_power_notify_touch_from_isr(void);

/** Task-context: record user interaction and wake the screen if dimmed/sleeping. */
void app_agy_power_notify_activity(void);

/** Task-context: record USB activity so external power status updates immediately. */
void app_agy_power_notify_usb_activity(void);

/** Set target screen brightness (10-100%) and optionally persist to NVS. */
void app_agy_power_set_brightness(uint8_t percent, bool persist);

/** Cycle brightness through 25% -> 50% -> 75% -> 100% presets and persist to NVS. */
void app_agy_power_cycle_brightness(void);

/** Set power management policy mode and persist to NVS. */
void app_agy_power_set_mode(app_agy_pwr_mode_t mode);

/** Request immediate screen-off power saving until next touch/button/USB wake. */
void app_agy_power_request_sleep(void);

/** Return true when the display is currently in Sleep-In state. */
bool app_agy_power_is_sleeping(void);

/** Return true when the display is currently auto-dimmed. */
bool app_agy_power_is_dimmed(void);

#ifdef __cplusplus
}
#endif
