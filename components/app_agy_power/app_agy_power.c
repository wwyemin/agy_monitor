// SPDX-License-Identifier: Apache-2.0

#include "app_agy_power.h"

#include <string.h>

#include "app_agy_net.h"
#include "app_display.h"
#include "bsp/esp_mosaico.h"
#include "esp_attr.h"
#include "esp_gsp_esp_lcd.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sdkconfig.h"

static const char *TAG = "agy_power";

#define AGY_PWR_NVS_NS "agy_cfg"
#define AGY_PWR_NVS_BRIGHT_KEY "bright_pct"
#define AGY_PWR_NVS_MODE_KEY "pwr_mode"

#define BRIGHT_MIN_PCT 10U
#define BRIGHT_MAX_PCT 100U
#define BRIGHT_DEFAULT_PCT 70U
#define LOW_BATT_SOC_PCT 15U
#define CRIT_BATT_SOC_PCT 5U

#define BATT_FLAG_DSG 0x0001U
#define BATT_FLAG_SYSDWN 0x0002U

#define DIM_NORMAL_MS 30000ULL
#define SLEEP_NORMAL_MS 90000ULL
#define DIM_LOW_BATT_MS 15000ULL
#define SLEEP_LOW_BATT_MS 30000ULL
#define DIM_ECO_BATT_MS 15000ULL
#define SLEEP_ECO_BATT_MS 45000ULL
#define DIM_ECO_USB_MS 60000ULL
#define CRIT_BATT_GRACE_MS 15000ULL

#define BATT_POLL_AWAKE_MS 5000ULL
#define BATT_POLL_DIM_MS 15000ULL
#define BATT_POLL_SLEEP_MS 30000ULL

typedef enum {
    DISPLAY_AWAKE = 0,
    DISPLAY_DIMMED,
    DISPLAY_SLEEPING,
} display_state_t;

static struct {
    portMUX_TYPE lock;
    esp_gsp_handle_t ui;
    app_agy_ui_handle_t ui_ctrl;
    TaskHandle_t task;
    esp_gsp_esp_lcd_pause_t *sleep_pause;

    bool initialized;
    bool battery_ready;
    bool batt_valid;
    bsp_battery_status_t batt;
    uint64_t last_batt_poll_ms;
    uint64_t crit_since_ms;

    uint8_t user_brightness;
    uint8_t hw_brightness;
    app_agy_pwr_mode_t mode;
    display_state_t display_state;

    uint64_t last_activity_ms;
    volatile bool touch_wake_pending;
    bool sleep_requested;
    bool persist_bright_pending;
    bool persist_mode_pending;

    bool prev_on_battery;
    bool net_mode_initialized;
    app_agy_net_pwr_mode_t last_net_mode;
    app_agy_power_state_t last_ui_state;
    bool has_sent_ui_state;
} s_pwr = {
    .lock = portMUX_INITIALIZER_UNLOCKED,
    .user_brightness = BRIGHT_DEFAULT_PCT,
    .hw_brightness = BRIGHT_DEFAULT_PCT,
    .mode = APP_AGY_PWR_MODE_AUTO,
    .display_state = DISPLAY_AWAKE,
};

static uint64_t uptime_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000LL);
}

static uint8_t clamp_brightness(uint8_t pct)
{
    if (pct < BRIGHT_MIN_PCT) {
        return BRIGHT_MIN_PCT;
    }
    if (pct > BRIGHT_MAX_PCT) {
        return BRIGHT_MAX_PCT;
    }
    return pct;
}

static uint8_t min_u8(uint8_t a, uint8_t b)
{
    return (a < b) ? a : b;
}

static void load_nvs_settings(void)
{
    nvs_handle_t handle;
    if (nvs_open(AGY_PWR_NVS_NS, NVS_READONLY, &handle) != ESP_OK) {
        return;
    }
    uint8_t bright = BRIGHT_DEFAULT_PCT;
    if (nvs_get_u8(handle, AGY_PWR_NVS_BRIGHT_KEY, &bright) == ESP_OK) {
        s_pwr.user_brightness = clamp_brightness(bright);
        s_pwr.hw_brightness = s_pwr.user_brightness;
    }
    uint8_t mode_val = (uint8_t)APP_AGY_PWR_MODE_AUTO;
    if (nvs_get_u8(handle, AGY_PWR_NVS_MODE_KEY, &mode_val) == ESP_OK &&
        mode_val <= (uint8_t)APP_AGY_PWR_MODE_ALWAYS) {
        s_pwr.mode = (app_agy_pwr_mode_t)mode_val;
    }
    nvs_close(handle);
}

static void save_nvs_u8(const char *key, uint8_t value)
{
    nvs_handle_t handle;
    if (nvs_open(AGY_PWR_NVS_NS, NVS_READWRITE, &handle) != ESP_OK) {
        return;
    }
    if (nvs_set_u8(handle, key, value) == ESP_OK) {
        (void)nvs_commit(handle);
    }
    nvs_close(handle);
}

esp_err_t app_agy_power_init(void)
{
    if (s_pwr.initialized) {
        return ESP_OK;
    }

    /*
     * Dynamic frequency scaling (DFS) is intentionally omitted on ESP32-S31:
     * 250 MHz PSRAM XIP and DMA2D display transfers do not hold esp_pm locks,
     * so scaling down to XTAL 40 MHz triggers MSPI PSRAM ISR faults.
     */
    load_nvs_settings();
    s_pwr.last_activity_ms = uptime_ms();
    s_pwr.initialized = true;
    return ESP_OK;
}

static void init_power_hardware(void)
{
    /* Keep unused audio codec rail and status LED off to minimize quiescent draw. */
    (void)bsp_power_set_codec_3v3(false);
    const esp_err_t led_err = bsp_led_set(false);
    if (led_err != ESP_OK && led_err != ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGW(TAG, "Status LED off failed (%s)", esp_err_to_name(led_err));
    }

    if (bsp_battery_init() == ESP_OK) {
        s_pwr.battery_ready = true;
        if (bsp_battery_read(&s_pwr.batt) == ESP_OK) {
            s_pwr.batt_valid = true;
            s_pwr.last_batt_poll_ms = uptime_ms();
            ESP_LOGI(TAG, "Battery gauge ready: %u%% %dmV %dmA",
                     (unsigned)s_pwr.batt.state_of_charge,
                     (int)s_pwr.batt.voltage_mv,
                     (int)s_pwr.batt.current_ma);
        }
    } else {
        ESP_LOGW(TAG, "Battery fuel gauge unavailable; using USB link heuristic");
    }
}

uint8_t app_agy_power_get_initial_brightness(void)
{
    return s_pwr.user_brightness;
}

static void apply_hw_brightness_paused(uint8_t pct)
{
    if (s_pwr.ui == NULL || s_pwr.display_state == DISPLAY_SLEEPING) {
        return;
    }
    esp_gsp_esp_lcd_pause_t *pause = NULL;
    if (esp_gsp_esp_lcd_pause(s_pwr.ui, 1000, &pause) == ESP_OK) {
        (void)app_display_set_brightness(pct);
        (void)esp_gsp_esp_lcd_resume_paused(pause, &s_pwr.ui);
        s_pwr.hw_brightness = pct;
    }
}

static void enter_display_sleep(void)
{
    if (s_pwr.ui == NULL || s_pwr.display_state == DISPLAY_SLEEPING) {
        return;
    }
    esp_gsp_esp_lcd_pause_t *pause = NULL;
    if (esp_gsp_esp_lcd_pause(s_pwr.ui, 1000, &pause) == ESP_OK) {
        s_pwr.sleep_pause = pause;
        (void)app_display_set_sleep(true, 0);
        taskENTER_CRITICAL(&s_pwr.lock);
        s_pwr.display_state = DISPLAY_SLEEPING;
        s_pwr.hw_brightness = 0;
        taskEXIT_CRITICAL(&s_pwr.lock);
        ESP_LOGI(TAG, "Display entered Sleep-In");
    }
}

static void exit_display_sleep(uint8_t wake_bright)
{
    if (s_pwr.ui == NULL || s_pwr.display_state != DISPLAY_SLEEPING) {
        return;
    }
    (void)app_display_set_sleep(false, wake_bright);
    if (s_pwr.sleep_pause != NULL) {
        (void)esp_gsp_esp_lcd_resume_paused(s_pwr.sleep_pause, &s_pwr.ui);
        s_pwr.sleep_pause = NULL;
    }
    taskENTER_CRITICAL(&s_pwr.lock);
    s_pwr.display_state = DISPLAY_AWAKE;
    s_pwr.hw_brightness = wake_bright;
    taskEXIT_CRITICAL(&s_pwr.lock);
    ESP_LOGI(TAG, "Display woke up (brightness=%u%%)", (unsigned)wake_bright);
}

static int32_t sync_sec_for_net_mode(app_agy_net_pwr_mode_t net_mode)
{
    switch (net_mode) {
    case APP_AGY_NET_PWR_BATTERY_AWAKE:
        return 30;
    case APP_AGY_NET_PWR_BATTERY_ECO:
    case APP_AGY_NET_PWR_SLEEP:
        return 60;
    case APP_AGY_NET_PWR_USB_ACTIVE:
    case APP_AGY_NET_PWR_NORMAL:
    default:
        return 10;
    }
}

static void power_task(void *arg)
{
    (void)arg;
    while (true) {
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        const uint64_t now = uptime_ms();

        uint8_t user_bright = BRIGHT_DEFAULT_PCT;
        app_agy_pwr_mode_t mode = APP_AGY_PWR_MODE_AUTO;
        bool sleep_req = false;
        bool save_bright = false;
        bool save_mode = false;
        bool touch_wake = false;
        uint64_t last_act = 0;

        taskENTER_CRITICAL(&s_pwr.lock);
        if (s_pwr.touch_wake_pending) {
            s_pwr.touch_wake_pending = false;
            s_pwr.last_activity_ms = now;
            s_pwr.sleep_requested = false;
            touch_wake = true;
        }
        user_bright = s_pwr.user_brightness;
        mode = s_pwr.mode;
        sleep_req = s_pwr.sleep_requested;
        s_pwr.sleep_requested = false;
        save_bright = s_pwr.persist_bright_pending;
        s_pwr.persist_bright_pending = false;
        save_mode = s_pwr.persist_mode_pending;
        s_pwr.persist_mode_pending = false;
        last_act = s_pwr.last_activity_ms;
        taskEXIT_CRITICAL(&s_pwr.lock);
        (void)touch_wake;

        if (save_bright) {
            save_nvs_u8(AGY_PWR_NVS_BRIGHT_KEY, user_bright);
        }
        if (save_mode) {
            save_nvs_u8(AGY_PWR_NVS_MODE_KEY, (uint8_t)mode);
        }

        const uint64_t poll_interval =
            (s_pwr.display_state == DISPLAY_SLEEPING)
                ? BATT_POLL_SLEEP_MS
                : ((s_pwr.display_state == DISPLAY_DIMMED) ? BATT_POLL_DIM_MS : BATT_POLL_AWAKE_MS);
        if (s_pwr.battery_ready &&
            (!s_pwr.batt_valid || (now - s_pwr.last_batt_poll_ms >= poll_interval))) {
            if (bsp_battery_read(&s_pwr.batt) == ESP_OK) {
                s_pwr.batt_valid = true;
            }
            s_pwr.last_batt_poll_ms = now;
        }

        const bool usb_active = app_agy_net_is_usb_active();
        bool on_battery = !usb_active;
        bool charging = false;
        bool low_battery = false;
        bool critical_battery = false;
        int32_t soc_pct = -1;
        int32_t voltage_mv = 0;
        int32_t current_ma = 0;
        int32_t tte_min = -1;

        if (s_pwr.batt_valid) {
            const bool dsg = (s_pwr.batt.status_flags & BATT_FLAG_DSG) != 0U;
            const bool sysdwn = (s_pwr.batt.status_flags & BATT_FLAG_SYSDWN) != 0U;
            soc_pct = (int32_t)s_pwr.batt.state_of_charge;
            voltage_mv = (int32_t)s_pwr.batt.voltage_mv;
            current_ma = (int32_t)s_pwr.batt.current_ma;
            charging = (!dsg && s_pwr.batt.current_ma > 2);
            on_battery = !usb_active &&
                         (dsg || s_pwr.batt.average_current_ma < -5 || s_pwr.batt.current_ma < -5);
            low_battery = on_battery && (s_pwr.batt.state_of_charge <= LOW_BATT_SOC_PCT);
            critical_battery =
                on_battery && (s_pwr.batt.state_of_charge <= CRIT_BATT_SOC_PCT || sysdwn);
            if (on_battery && s_pwr.batt.time_to_empty_min != 0xFFFFU) {
                tte_min = (int32_t)s_pwr.batt.time_to_empty_min;
            }
        }

        if (critical_battery) {
            if (s_pwr.crit_since_ms == 0) {
                s_pwr.crit_since_ms = now;
            }
        } else {
            s_pwr.crit_since_ms = 0;
        }

        if (s_pwr.prev_on_battery && !on_battery) {
            /* Wake immediately when external USB power is plugged in. */
            taskENTER_CRITICAL(&s_pwr.lock);
            s_pwr.last_activity_ms = now;
            last_act = now;
            taskEXIT_CRITICAL(&s_pwr.lock);
        }
        s_pwr.prev_on_battery = on_battery;

        const uint64_t idle_ms = (now >= last_act) ? (now - last_act) : 0ULL;
        const bool crit_sleep =
            (s_pwr.crit_since_ms > 0) && (now - s_pwr.crit_since_ms >= CRIT_BATT_GRACE_MS);

        display_state_t target_disp = DISPLAY_AWAKE;
        uint8_t target_bright = user_bright;

        if (sleep_req || crit_sleep) {
            target_disp = DISPLAY_SLEEPING;
            target_bright = 0;
        } else if (mode == APP_AGY_PWR_MODE_ALWAYS) {
            target_disp = DISPLAY_AWAKE;
            target_bright = low_battery ? min_u8(user_bright, 35U) : user_bright;
        } else if (on_battery) {
            const uint64_t dim_ms =
                (mode == APP_AGY_PWR_MODE_ECO) ? DIM_ECO_BATT_MS
                                               : (low_battery ? DIM_LOW_BATT_MS : DIM_NORMAL_MS);
            const uint64_t sleep_ms =
                (mode == APP_AGY_PWR_MODE_ECO) ? SLEEP_ECO_BATT_MS
                                               : (low_battery ? SLEEP_LOW_BATT_MS : SLEEP_NORMAL_MS);
            if (idle_ms >= sleep_ms) {
                target_disp = DISPLAY_SLEEPING;
                target_bright = 0;
            } else if (idle_ms >= dim_ms) {
                target_disp = DISPLAY_DIMMED;
                target_bright =
                    min_u8(user_bright, (mode == APP_AGY_PWR_MODE_ECO || low_battery) ? 15U : 20U);
            } else {
                target_disp = DISPLAY_AWAKE;
                target_bright = low_battery ? min_u8(user_bright, 30U) : user_bright;
            }
        } else {
            if (mode == APP_AGY_PWR_MODE_ECO && idle_ms >= DIM_ECO_USB_MS) {
                target_disp = DISPLAY_DIMMED;
                target_bright = min_u8(user_bright, 25U);
            } else {
                target_disp = DISPLAY_AWAKE;
                target_bright = user_bright;
            }
        }

        if (target_disp == DISPLAY_SLEEPING) {
            if (s_pwr.display_state != DISPLAY_SLEEPING) {
                enter_display_sleep();
            }
        } else {
            if (s_pwr.display_state == DISPLAY_SLEEPING) {
                exit_display_sleep(target_bright);
                if (!usb_active) {
                    app_agy_net_request_refresh();
                }
            } else if (target_bright != s_pwr.hw_brightness) {
                apply_hw_brightness_paused(target_bright);
            }
            taskENTER_CRITICAL(&s_pwr.lock);
            s_pwr.display_state = target_disp;
            taskEXIT_CRITICAL(&s_pwr.lock);
        }

        app_agy_net_pwr_mode_t net_mode = APP_AGY_NET_PWR_NORMAL;
        if (s_pwr.display_state == DISPLAY_SLEEPING && on_battery) {
            net_mode = APP_AGY_NET_PWR_SLEEP;
        } else if (!on_battery && usb_active) {
            net_mode = APP_AGY_NET_PWR_USB_ACTIVE;
        } else if (!on_battery || mode == APP_AGY_PWR_MODE_ALWAYS) {
            net_mode = APP_AGY_NET_PWR_NORMAL;
        } else if (mode == APP_AGY_PWR_MODE_ECO || low_battery ||
                   s_pwr.display_state == DISPLAY_DIMMED) {
            net_mode = APP_AGY_NET_PWR_BATTERY_ECO;
        } else {
            net_mode = APP_AGY_NET_PWR_BATTERY_AWAKE;
        }

        if (!s_pwr.net_mode_initialized || net_mode != s_pwr.last_net_mode) {
            app_agy_net_set_power_mode(net_mode);
            s_pwr.last_net_mode = net_mode;
            s_pwr.net_mode_initialized = true;
        }

        const app_agy_power_state_t ui_state = {
            .valid = true,
            .on_battery = on_battery,
            .charging = charging,
            .low_battery = low_battery,
            .soc_pct = soc_pct,
            .voltage_mv = voltage_mv,
            .current_ma = current_ma,
            .tte_min = tte_min,
            .user_brightness = user_bright,
            .active_brightness = (s_pwr.display_state == DISPLAY_SLEEPING) ? 0U : target_bright,
            .dimmed = (s_pwr.display_state == DISPLAY_DIMMED),
            .mode = mode,
            .effective_sync_sec = sync_sec_for_net_mode(net_mode),
        };
        if (s_pwr.ui_ctrl != NULL &&
            (!s_pwr.has_sent_ui_state ||
             memcmp(&s_pwr.last_ui_state, &ui_state, sizeof(ui_state)) != 0)) {
            app_agy_ui_submit_power_state(s_pwr.ui_ctrl, &ui_state);
            s_pwr.last_ui_state = ui_state;
            s_pwr.has_sent_ui_state = true;
        }
    }
}

esp_err_t app_agy_power_start(esp_gsp_handle_t ui, app_agy_ui_handle_t ui_ctrl)
{
    s_pwr.ui = ui;
    s_pwr.ui_ctrl = ui_ctrl;
    s_pwr.last_activity_ms = uptime_ms();

    if (s_pwr.task != NULL) {
        return ESP_OK;
    }
    init_power_hardware();
    if (xTaskCreate(power_task, "agy_power", 6144, NULL, 3, &s_pwr.task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    xTaskNotifyGive(s_pwr.task);
    return ESP_OK;
}

void IRAM_ATTR app_agy_power_notify_touch_from_isr(void)
{
    BaseType_t woken = pdFALSE;
    taskENTER_CRITICAL_ISR(&s_pwr.lock);
    s_pwr.touch_wake_pending = true;
    taskEXIT_CRITICAL_ISR(&s_pwr.lock);

    if (s_pwr.task != NULL) {
        vTaskNotifyGiveFromISR(s_pwr.task, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

void app_agy_power_notify_activity(void)
{
    const uint64_t now = uptime_ms();
    taskENTER_CRITICAL(&s_pwr.lock);
    s_pwr.last_activity_ms = now;
    s_pwr.sleep_requested = false;
    const bool need_wake = (s_pwr.display_state != DISPLAY_AWAKE);
    taskEXIT_CRITICAL(&s_pwr.lock);

    if (need_wake && s_pwr.task != NULL) {
        xTaskNotifyGive(s_pwr.task);
    }
}

void app_agy_power_notify_usb_activity(void)
{
    if (s_pwr.task != NULL && s_pwr.prev_on_battery) {
        xTaskNotifyGive(s_pwr.task);
    }
}

void app_agy_power_set_brightness(uint8_t percent, bool persist)
{
    const uint8_t clamped = clamp_brightness(percent);
    const uint64_t now = uptime_ms();

    taskENTER_CRITICAL(&s_pwr.lock);
    s_pwr.user_brightness = clamped;
    s_pwr.last_activity_ms = now;
    s_pwr.sleep_requested = false;
    if (persist) {
        s_pwr.persist_bright_pending = true;
    }
    taskEXIT_CRITICAL(&s_pwr.lock);

    if (s_pwr.task != NULL) {
        xTaskNotifyGive(s_pwr.task);
    }
}

void app_agy_power_cycle_brightness(void)
{
    static const uint8_t k_presets[] = {25U, 50U, 75U, 100U};
    uint8_t current = BRIGHT_DEFAULT_PCT;
    taskENTER_CRITICAL(&s_pwr.lock);
    current = s_pwr.user_brightness;
    taskEXIT_CRITICAL(&s_pwr.lock);

    uint8_t next = k_presets[0];
    for (size_t i = 0; i < sizeof(k_presets); ++i) {
        if (current < k_presets[i]) {
            next = k_presets[i];
            break;
        }
    }
    app_agy_power_set_brightness(next, true);
}

void app_agy_power_set_mode(app_agy_pwr_mode_t mode)
{
    if (mode > APP_AGY_PWR_MODE_ALWAYS) {
        mode = APP_AGY_PWR_MODE_AUTO;
    }
    const uint64_t now = uptime_ms();

    taskENTER_CRITICAL(&s_pwr.lock);
    s_pwr.mode = mode;
    s_pwr.last_activity_ms = now;
    s_pwr.sleep_requested = false;
    s_pwr.persist_mode_pending = true;
    taskEXIT_CRITICAL(&s_pwr.lock);

    if (s_pwr.task != NULL) {
        xTaskNotifyGive(s_pwr.task);
    }
}

void app_agy_power_request_sleep(void)
{
    taskENTER_CRITICAL(&s_pwr.lock);
    s_pwr.sleep_requested = true;
    taskEXIT_CRITICAL(&s_pwr.lock);

    if (s_pwr.task != NULL) {
        xTaskNotifyGive(s_pwr.task);
    }
}

bool app_agy_power_is_sleeping(void)
{
    taskENTER_CRITICAL(&s_pwr.lock);
    const bool sleeping = (s_pwr.display_state == DISPLAY_SLEEPING);
    taskEXIT_CRITICAL(&s_pwr.lock);
    return sleeping;
}

bool app_agy_power_is_dimmed(void)
{
    taskENTER_CRITICAL(&s_pwr.lock);
    const bool dimmed = (s_pwr.display_state == DISPLAY_DIMMED);
    taskEXIT_CRITICAL(&s_pwr.lock);
    return dimmed;
}
