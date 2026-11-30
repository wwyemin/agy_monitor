// SPDX-License-Identifier: Apache-2.0

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "app_agy_ui.h"
#include "gsp_sim_bridge.h"

static struct {
    esp_gsp_handle_t ui;
    app_agy_ui_handle_t controller;
    void *demo_timer;
    uint32_t last_seen_seq;
    int pending_reply_ticks;
    int demo_quota;
    app_agy_link_t demo_link;
    app_agy_power_state_t sim_pwr;
} backend;

static int32_t host_tz_offset_sec(void)
{
    const time_t now = time(NULL);
    struct tm local_tm;
    localtime_r(&now, &local_tm);
#if defined(__APPLE__) || defined(__linux__)
    return (int32_t)local_tm.tm_gmtoff;
#else
    return 28800;
#endif
}

static void push_demo_snapshot(uint32_t ack_seq, int quota_pct, const char *state_str,
                               app_agy_link_t link)
{
    app_agy_snapshot_t snap;
    app_agy_snapshot_init(&snap);
    const int64_t now_sec = (int64_t)time(NULL);
    snap.epoch_sec = now_sec;
    snap.weekly_reset_epoch = now_sec + 5LL * 86400LL + 18LL * 3600LL + 20LL * 60LL;
    snap.tz_offset_sec = host_tz_offset_sec();
    snap.quota_pct = quota_pct;
    snap.ctx_pct = 34;
    snap.active_sessions = 2;
    snap.auto_interval_sec = 10;
    snap.ack_refresh_seq = ack_seq;
    snprintf(snap.quota_window, sizeof(snap.quota_window), "%s", "5H 周期");
    snprintf(snap.quota_reset, sizeof(snap.quota_reset), "%s", "重置 3h 12m");
    snprintf(snap.quota_sub, sizeof(snap.quota_sub), "%s", "Pro · 周余 91%");
    snprintf(snap.quota_weekly_reset, sizeof(snap.quota_weekly_reset), "%s", "5d 18h 20m");
    snprintf(snap.model, sizeof(snap.model), "%s", "Gemini 4 Neon (High)");
    snprintf(snap.state, sizeof(snap.state), "%s", state_str);
    snprintf(snap.workspace, sizeof(snap.workspace), "%s", "ESP-MOSAICO · main");
    snprintf(snap.mac_host, sizeof(snap.mac_host), "%s", "192.168.1.23:18765");
    snap.valid = true;
    app_agy_ui_submit_sync(backend.controller, &snap, link);
}

static void on_sim_brightness(uint8_t brightness_pct, bool commit, void *ctx)
{
    (void)commit;
    (void)ctx;
    backend.sim_pwr.user_brightness = brightness_pct;
    backend.sim_pwr.active_brightness = brightness_pct;
    backend.sim_pwr.dimmed = false;
    app_agy_ui_submit_power_state(backend.controller, &backend.sim_pwr);
}

static void on_sim_power_mode(app_agy_pwr_mode_t mode, void *ctx)
{
    (void)ctx;
    backend.sim_pwr.mode = mode;
    backend.sim_pwr.effective_sync_sec =
        (mode == APP_AGY_PWR_MODE_ECO) ? 60 : ((mode == APP_AGY_PWR_MODE_AUTO) ? 30 : 10);
    app_agy_ui_submit_power_state(backend.controller, &backend.sim_pwr);
}

static void on_sim_sleep_requested(void *ctx)
{
    (void)ctx;
    printf("[sim] sleep requested\n");
}

static void on_sim_tick(esp_gsp_handle_t ui, void *user_ctx)
{
    (void)ui;
    (void)user_ctx;
    uint32_t seq = 0;
    bool syncing = false;
    app_agy_ui_get_poll_state(backend.controller, &seq, &syncing);

    if (seq > backend.last_seen_seq && backend.pending_reply_ticks == 0) {
        backend.pending_reply_ticks = 3;
    }
    if (backend.pending_reply_ticks > 0) {
        backend.pending_reply_ticks--;
        if (backend.pending_reply_ticks == 0) {
            backend.last_seen_seq = seq;
            backend.demo_quota = (backend.demo_quota > 10) ? (backend.demo_quota - 1) : 78;
            backend.demo_link = (backend.demo_link == APP_AGY_LINK_USB)
                                    ? APP_AGY_LINK_WIFI
                                    : APP_AGY_LINK_USB;
            backend.sim_pwr.on_battery = (backend.demo_link == APP_AGY_LINK_WIFI);
            app_agy_ui_submit_power_state(backend.controller, &backend.sim_pwr);
            push_demo_snapshot(seq, backend.demo_quota, "RUNNING", backend.demo_link);
        }
    }
}

esp_gsp_err_t gsp_bridge_app_init(esp_gsp_handle_t ui)
{
    backend.ui = ui;
    backend.demo_quota = 78;
    backend.demo_link = APP_AGY_LINK_USB;
    backend.sim_pwr = (app_agy_power_state_t){
        .valid = true,
        .on_battery = true,
        .charging = false,
        .low_battery = false,
        .soc_pct = 84,
        .voltage_mv = 3910,
        .current_ma = -42,
        .tte_min = 95,
        .user_brightness = 70,
        .active_brightness = 70,
        .dimmed = false,
        .mode = APP_AGY_PWR_MODE_AUTO,
        .effective_sync_sec = 30,
    };

    const app_agy_ui_callbacks_t cbs = {
        .on_brightness_changed = on_sim_brightness,
        .on_power_mode_changed = on_sim_power_mode,
        .on_sleep_requested = on_sim_sleep_requested,
        .user_ctx = NULL,
    };
    const esp_gsp_err_t err = app_agy_ui_create(ui, &cbs, &backend.controller);
    if (err != ESP_GSP_OK) {
        return err;
    }
    app_agy_ui_submit_power_state(backend.controller, &backend.sim_pwr);
    push_demo_snapshot(0, backend.demo_quota, "RUNNING", backend.demo_link);
    backend.demo_timer = esp_gsp_timer_create(ui, 250U, on_sim_tick, NULL);
    return ESP_GSP_OK;
}

void gsp_bridge_app_deinit(esp_gsp_handle_t ui)
{
    if (backend.demo_timer) {
        (void)esp_gsp_timer_delete(ui, backend.demo_timer);
        backend.demo_timer = NULL;
    }
    (void)app_agy_ui_destroy(&backend.controller);
}
