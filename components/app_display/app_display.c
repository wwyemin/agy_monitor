// SPDX-License-Identifier: Apache-2.0

#include "app_display.h"

#include "bsp/esp_mosaico.h"
#include "esp_check.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "gsp_board";

#define CO5300_QSPI_CMD(cmd) ((int)((0x02U << 24) | (((uint32_t)(cmd) & 0xFFU) << 8)))
#define CO5300_CMD_SLPIN 0x10U
#define CO5300_CMD_SLPOUT 0x11U
#define CO5300_SLEEP_DELAY_MS 120U

static bool s_sleeping = false;

static esp_err_t board_display_init(esp_display_present_target_config_t *out_target)
{
    ESP_RETURN_ON_FALSE(out_target != NULL, ESP_ERR_INVALID_ARG, TAG,
                        "present target is null");

    const bsp_display_config_t config = BSP_DISPLAY_DEFAULT_CONFIG();
    esp_lcd_panel_handle_t panel = NULL;
    ESP_RETURN_ON_ERROR(bsp_display_new(&config, &panel), TAG,
                        "initialize CO5300");
    ESP_RETURN_ON_FALSE(panel != NULL && bsp_display_get_panel_io() != NULL,
                        ESP_ERR_INVALID_STATE, TAG, "panel/io missing");

    *out_target = (esp_display_present_target_config_t) {
        .hw = {
            .panel = panel,
            .io = bsp_display_get_panel_io(),
            .panel_type = ESP_DISPLAY_PRESENT_PANEL_IO,
            .input_pixel_format = ESP_DISPLAY_PRESENT_PIXEL_FORMAT_RGB565,
            .rotation = ESP_DISPLAY_PRESENT_ROTATE_0,
            .swap_bytes = true,
#if CONFIG_BSP_CO5300_ENABLE_TE
            .te_enabled = true,
            .te_sync = {
                .gpio_num = BSP_LCD_TE,
                .bus_freq_hz = BSP_LCD_PIXEL_CLOCK_HZ,
                .data_lines = BSP_LCD_DATA_WIDTH,
            },
#endif
        },
        .fb = {
            .mode = ESP_DISPLAY_PRESENT_MODE_AUTO,
        },
    };
    const char *te_mode = "off";
    int te_gpio = -1;
#if CONFIG_BSP_CO5300_ENABLE_TE
    te_mode = "on";
    te_gpio = BSP_LCD_TE;
#endif
    ESP_LOGI(TAG, "GSP present target %dx%d RGB565 TE=%s GPIO=%d",
             BSP_LCD_H_RES, BSP_LCD_V_RES, te_mode, te_gpio);
    return ESP_OK;
}

static esp_err_t board_touch_init(esp_lcd_touch_handle_t *out_touch)
{
    ESP_RETURN_ON_FALSE(out_touch != NULL, ESP_ERR_INVALID_ARG, TAG,
                        "touch output is null");
    const esp_err_t err = bsp_touch_new(BSP_LCD_ROTATION_DEFAULT, out_touch);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "touch unavailable (%s); continuing without it",
                 esp_err_to_name(err));
        *out_touch = NULL;
        return ESP_OK;
    }
    return ESP_OK;
}

esp_err_t app_display_init(esp_gsp_esp_lcd_config_t *out_config)
{
    ESP_RETURN_ON_FALSE(out_config != NULL, ESP_ERR_INVALID_ARG, TAG, "output is null");
    esp_gsp_esp_lcd_config_t config = ESP_GSP_ESP_LCD_CONFIG_INIT();
    /* CO5300 QSPI requires both the X origin and width in multiples of 4 pixels.
     * GSP defaults to no expansion; the BSP rounder only covers LVGL. */
    config.render_alignment = (esp_display_present_render_alignment_t) {
        .x_pixels = 4,
        .width_pixels = 4,
    };
    ESP_RETURN_ON_ERROR(board_display_init(&config.display), TAG, "display initialization");
    ESP_RETURN_ON_ERROR(board_touch_init(&config.touch), TAG, "touch initialization");
    *out_config = config;
    return ESP_OK;
}

esp_err_t app_display_set_brightness(uint8_t brightness_percent)
{
    if (brightness_percent > 100U) {
        brightness_percent = 100U;
    }
    if (s_sleeping) {
        return ESP_OK;
    }
    return bsp_display_brightness_set((int)brightness_percent);
}

esp_err_t app_display_set_sleep(bool sleep, uint8_t wake_brightness_percent)
{
    esp_lcd_panel_handle_t panel = bsp_display_get_panel();
    esp_lcd_panel_io_handle_t io = bsp_display_get_panel_io();
    ESP_RETURN_ON_FALSE(panel != NULL && io != NULL, ESP_ERR_INVALID_STATE, TAG,
                        "panel/io missing");
    if (sleep == s_sleeping) {
        return ESP_OK;
    }

    if (sleep) {
        (void)bsp_display_brightness_set(0);
        ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, false), TAG, "DISPOFF failed");
        ESP_RETURN_ON_ERROR(
            esp_lcd_panel_io_tx_param(io, CO5300_QSPI_CMD(CO5300_CMD_SLPIN), NULL, 0),
            TAG, "SLPIN failed");
        vTaskDelay(pdMS_TO_TICKS(CO5300_SLEEP_DELAY_MS));
        s_sleeping = true;
    } else {
        ESP_RETURN_ON_ERROR(
            esp_lcd_panel_io_tx_param(io, CO5300_QSPI_CMD(CO5300_CMD_SLPOUT), NULL, 0),
            TAG, "SLPOUT failed");
        vTaskDelay(pdMS_TO_TICKS(CO5300_SLEEP_DELAY_MS));
        if (wake_brightness_percent > 100U) {
            wake_brightness_percent = 100U;
        }
        (void)bsp_display_brightness_set((int)wake_brightness_percent);
        ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), TAG, "DISPON failed");
        s_sleeping = false;
    }
    return ESP_OK;
}
