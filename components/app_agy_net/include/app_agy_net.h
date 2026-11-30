// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <stdbool.h>

#include "app_agy_ui.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    APP_AGY_NET_PWR_USB_ACTIVE = 0,
    APP_AGY_NET_PWR_NORMAL,
    APP_AGY_NET_PWR_BATTERY_AWAKE,
    APP_AGY_NET_PWR_BATTERY_ECO,
    APP_AGY_NET_PWR_SLEEP,
} app_agy_net_pwr_mode_t;

/**
 * Start background Wi-Fi fallback sync using Vibe Mode shared credentials.
 * Safe when no Wi-Fi credentials are stored (continues in USB-only mode).
 */
esp_err_t app_agy_net_start(app_agy_ui_handle_t ui_ctrl);

/** Record recent USB Iris RPC traffic and optionally update saved Mac HTTP host. */
void app_agy_net_notify_usb_activity(const char *mac_host);

/** Wake the Wi-Fi task immediately when manual refresh is requested off-USB. */
void app_agy_net_request_refresh(void);

/** Update Wi-Fi modem-sleep, radio active/stop state, and polling cadence for power management. */
void app_agy_net_set_power_mode(app_agy_net_pwr_mode_t mode);

/** Return true if USB Iris link is currently preferred/active. */
bool app_agy_net_is_usb_active(void);

#ifdef __cplusplus
}
#endif
