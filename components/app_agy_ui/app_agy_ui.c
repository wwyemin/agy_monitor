// SPDX-License-Identifier: Apache-2.0

#include "app_agy_ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#else
#include <time.h>
#endif

#define GSP_BUNDLE_ENABLE_RAW_IDS
#include "bundle_gsp.h"

#define UI_TIMER_PERIOD_MS 500U
#define SYNC_BUSY_TIMEOUT_MS 8000ULL
#define OFFLINE_MIN_TIMEOUT_MS 45000ULL
#define REFRESH_HAPTIC_MS 35U
#define TAP_HAPTIC_MS 20U
#define BRIGHTNESS_MIN_PCT 10U
#define BRIGHTNESS_MAX_PCT 100U
#define BRIGHTNESS_DEFAULT_PCT 70U

typedef struct {
    char clock_label[16];
    char date_label[24];
    char state_label[16];
    bool dot_active;
    bool dot_offline;
    bool dot_warn;
    bool link_usb_vis;
    bool link_wifi_vis;
    bool link_none_vis;

    char power_strip_label[48];
    char batt_strip_label[48];

    char quota_win_label[32];
    char quota_pct_label[16];
    char quota_reset_label[40];
    char quota_sub_label[48];
    char quota_weekly_reset_label[40];
    int32_t quota_bar;

    char sessions_label[24];
    char model_label[56];
    char ctx_label[24];
    int32_t ctx_bar;
    char workspace_label[56];

    bool refresh_idle_vis;
    bool refresh_busy_vis;
    char bright_btn_label[24];
    char auto_label[40];
    char sync_label[40];

    bool settings_overlay_vis;
    char bright_val_label[16];
    int32_t bright_slider;
    bool mode_auto_active_vis;
    bool mode_eco_active_vis;
    bool mode_always_active_vis;
    char power_hint_label[48];
    char batt_detail_label[96];
} render_cache_t;

struct app_agy_ui {
    esp_gsp_handle_t ui;
    app_agy_ui_callbacks_t callbacks;
    void *timer;

#ifdef ESP_PLATFORM
    portMUX_TYPE lock;
#endif

    app_agy_snapshot_t pending_snap;
    app_agy_link_t pending_link;
    bool has_pending_snap;
    bool pending_refresh_req;

    app_agy_power_state_t pending_pwr;
    bool has_pending_pwr;

    app_agy_snapshot_t active;
    app_agy_link_t active_link;
    app_agy_power_state_t active_pwr;
    uint64_t last_sync_uptime_ms;
    bool has_synced_once;

    uint32_t refresh_seq;
    bool syncing;
    uint64_t sync_start_ms;
    bool sync_timed_out;

    bool settings_open;
    bool slider_dragging;
    uint8_t ui_brightness;
    app_agy_pwr_mode_t ui_mode;

    render_cache_t cache;
};

static uint8_t clamp_brightness_u8(int32_t value)
{
    if (value < (int32_t)BRIGHTNESS_MIN_PCT) {
        return BRIGHTNESS_MIN_PCT;
    }
    if (value > (int32_t)BRIGHTNESS_MAX_PCT) {
        return BRIGHTNESS_MAX_PCT;
    }
    return (uint8_t)value;
}

static uint64_t read_uptime_ms(const struct app_agy_ui *ctx)
{
    if (ctx && ctx->callbacks.get_uptime_ms) {
        return ctx->callbacks.get_uptime_ms(ctx->callbacks.user_ctx);
    }
#ifdef ESP_PLATFORM
    return (uint64_t)(esp_timer_get_time() / 1000LL);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
#endif
}

static void lock_state(struct app_agy_ui *ctx)
{
#ifdef ESP_PLATFORM
    taskENTER_CRITICAL(&ctx->lock);
#else
    (void)ctx;
#endif
}

static void unlock_state(struct app_agy_ui *ctx)
{
#ifdef ESP_PLATFORM
    taskEXIT_CRITICAL(&ctx->lock);
#else
    (void)ctx;
#endif
}

static void seed_render_cache(render_cache_t *c)
{
    memset(c, 0, sizeof(*c));
    snprintf(c->clock_label, sizeof(c->clock_label), "%s", "--:--:--");
    snprintf(c->date_label, sizeof(c->date_label), "%s", "--/--");
    snprintf(c->state_label, sizeof(c->state_label), "%s", "OFFLINE");
    c->dot_active = false;
    c->dot_offline = true;
    c->dot_warn = false;
    c->link_usb_vis = false;
    c->link_wifi_vis = false;
    c->link_none_vis = true;

    snprintf(c->power_strip_label, sizeof(c->power_strip_label), "%s", "智能省电 · 亮度 70%");
    snprintf(c->batt_strip_label, sizeof(c->batt_strip_label), "%s", "供电检测中");

    snprintf(c->quota_win_label, sizeof(c->quota_win_label), "%s", "--");
    snprintf(c->quota_pct_label, sizeof(c->quota_pct_label), "%s", "--%");
    snprintf(c->quota_reset_label, sizeof(c->quota_reset_label), "%s", "--");
    snprintf(c->quota_sub_label, sizeof(c->quota_sub_label), "%s", "连接 USB 后自动同步");
    snprintf(c->quota_weekly_reset_label, sizeof(c->quota_weekly_reset_label), "%s", "--");
    c->quota_bar = 0;

    snprintf(c->sessions_label, sizeof(c->sessions_label), "%s", "活跃会话 --");
    snprintf(c->model_label, sizeof(c->model_label), "%s", "等待同步...");
    snprintf(c->ctx_label, sizeof(c->ctx_label), "%s", "上下文 --%");
    c->ctx_bar = 0;
    snprintf(c->workspace_label, sizeof(c->workspace_label), "%s", "请运行 Mac 伴侣脚本");

    c->refresh_idle_vis = true;
    c->refresh_busy_vis = false;
    snprintf(c->bright_btn_label, sizeof(c->bright_btn_label), "%s", "亮度 70%");
    snprintf(c->auto_label, sizeof(c->auto_label), "%s", "每 10 秒自动同步");
    snprintf(c->sync_label, sizeof(c->sync_label), "%s", "等待 Mac 同步...");

    c->settings_overlay_vis = false;
    snprintf(c->bright_val_label, sizeof(c->bright_val_label), "%s", "70%");
    c->bright_slider = BRIGHTNESS_DEFAULT_PCT;
    c->mode_auto_active_vis = true;
    c->mode_eco_active_vis = false;
    c->mode_always_active_vis = false;
    snprintf(c->power_hint_label, sizeof(c->power_hint_label), "%s", "电池自动降亮与息屏");
    snprintf(c->batt_detail_label, sizeof(c->batt_detail_label), "%s", "供电检测中");
}

static void sync_text(esp_gsp_handle_t ui, uint16_t bind, char *cached, size_t cap,
                      const char *next)
{
    if (strncmp(cached, next, cap) == 0) {
        return;
    }
    if (esp_gsp_set_text(ui, bind, next) == ESP_GSP_OK) {
        snprintf(cached, cap, "%s", next);
    }
}

static void sync_visible(esp_gsp_handle_t ui, uint16_t bind, bool *cached, bool next)
{
    if (*cached == next) {
        return;
    }
    if (esp_gsp_set_visible(ui, bind, next) == ESP_GSP_OK) {
        *cached = next;
    }
}

static void sync_value(esp_gsp_handle_t ui, uint16_t bind, int32_t *cached, int32_t next)
{
    if (*cached == next) {
        return;
    }
    if (esp_gsp_set_value(ui, bind, next) == ESP_GSP_OK) {
        *cached = next;
    }
}

static const char *mode_short_name(app_agy_pwr_mode_t mode)
{
    switch (mode) {
    case APP_AGY_PWR_MODE_ECO:
        return "极致续航";
    case APP_AGY_PWR_MODE_ALWAYS:
        return "常亮性能";
    case APP_AGY_PWR_MODE_AUTO:
    default:
        return "智能省电";
    }
}

static const char *mode_hint_text(app_agy_pwr_mode_t mode)
{
    switch (mode) {
    case APP_AGY_PWR_MODE_ECO:
        return "低电自动降亮与快息屏";
    case APP_AGY_PWR_MODE_ALWAYS:
        return "保持常亮（低电除外）";
    case APP_AGY_PWR_MODE_AUTO:
    default:
        return "电池自动降亮与息屏";
    }
}

static void render_ui(struct app_agy_ui *ctx, uint64_t now_ms)
{
    render_cache_t *c = &ctx->cache;
    const app_agy_snapshot_t *s = &ctx->active;
    const app_agy_power_state_t *p = &ctx->active_pwr;
    esp_gsp_handle_t ui = ctx->ui;

    int32_t eff_interval = s->auto_interval_sec;
    if (p->valid && p->effective_sync_sec > eff_interval) {
        eff_interval = p->effective_sync_sec;
    }
    const uint64_t offline_ms =
        (eff_interval > 0 && (uint64_t)eff_interval * 4500ULL > OFFLINE_MIN_TIMEOUT_MS)
            ? (uint64_t)eff_interval * 4500ULL
            : OFFLINE_MIN_TIMEOUT_MS;
    const bool is_offline =
        !ctx->has_synced_once || (now_ms - ctx->last_sync_uptime_ms > offline_ms);

    int64_t cur_epoch = 0;
    if (ctx->has_synced_once && s->epoch_sec > 0) {
        const uint64_t elapsed_sec = (now_ms - ctx->last_sync_uptime_ms) / 1000ULL;
        cur_epoch = s->epoch_sec + (int64_t)elapsed_sec;
    }

    char time_buf[10];
    char date_buf[16];
    const bool compact_clock =
        p->valid && (p->dimmed || (p->on_battery && p->mode == APP_AGY_PWR_MODE_ECO));
    if (compact_clock) {
        app_agy_format_clock(cur_epoch, s->tz_offset_sec, NULL, date_buf);
        app_agy_format_clock_hm(cur_epoch, s->tz_offset_sec, time_buf);
    } else {
        app_agy_format_clock(cur_epoch, s->tz_offset_sec, time_buf, date_buf);
    }
    sync_text(ui, GSP_MONITOR_BIND_CLOCK_LABEL, c->clock_label, sizeof(c->clock_label), time_buf);
    sync_text(ui, GSP_MONITOR_BIND_DATE_LABEL, c->date_label, sizeof(c->date_label), date_buf);

    const char *state_str = is_offline ? "OFFLINE" : (s->state[0] ? s->state : "IDLE");
    const bool is_error = (!is_offline && strcmp(state_str, "ERROR") == 0);
    const bool is_low_quota = (!is_offline && s->quota_pct >= 0 && s->quota_pct < 15);
    const bool show_warn = is_error || is_low_quota;
    const bool show_off = is_offline;
    const bool show_act = !show_off && !show_warn;

    sync_text(ui, GSP_MONITOR_BIND_STATE_LABEL, c->state_label, sizeof(c->state_label), state_str);
    sync_visible(ui, GSP_MONITOR_BIND_DOT_ACTIVE, &c->dot_active, show_act);
    sync_visible(ui, GSP_MONITOR_BIND_DOT_OFFLINE, &c->dot_offline, show_off);
    sync_visible(ui, GSP_MONITOR_BIND_DOT_WARN, &c->dot_warn, show_warn);

    const app_agy_link_t shown_link = is_offline ? APP_AGY_LINK_NONE : ctx->active_link;
    sync_visible(ui, GSP_MONITOR_BIND_LINK_USB_VIS, &c->link_usb_vis,
                 shown_link == APP_AGY_LINK_USB);
    sync_visible(ui, GSP_MONITOR_BIND_LINK_WIFI_VIS, &c->link_wifi_vis,
                 shown_link == APP_AGY_LINK_WIFI);
    sync_visible(ui, GSP_MONITOR_BIND_LINK_NONE_VIS, &c->link_none_vis,
                 shown_link == APP_AGY_LINK_NONE);

    const uint8_t shown_user_bright = p->valid ? p->user_brightness : ctx->ui_brightness;
    const uint8_t shown_active_bright = p->valid ? p->active_brightness : ctx->ui_brightness;
    const app_agy_pwr_mode_t shown_mode = p->valid ? p->mode : ctx->ui_mode;

    char pwr_strip[48];
    if (p->valid && p->dimmed) {
        snprintf(pwr_strip, sizeof(pwr_strip), "已降亮 · %u%%", (unsigned)shown_active_bright);
    } else if (p->valid && p->low_battery) {
        snprintf(pwr_strip, sizeof(pwr_strip), "低电省电 · 亮度 %u%%", (unsigned)shown_active_bright);
    } else {
        snprintf(pwr_strip, sizeof(pwr_strip), "%s · 亮度 %u%%",
                 mode_short_name(shown_mode), (unsigned)shown_active_bright);
    }
    sync_text(ui, GSP_MONITOR_BIND_POWER_STRIP_LABEL, c->power_strip_label,
              sizeof(c->power_strip_label), pwr_strip);

    char batt_strip[48];
    if (!p->valid) {
        snprintf(batt_strip, sizeof(batt_strip), "%s", "供电正常");
    } else if (p->soc_pct >= 0) {
        if (!p->on_battery && p->charging) {
            snprintf(batt_strip, sizeof(batt_strip), "USB充电 %d%%", (int)p->soc_pct);
        } else if (!p->on_battery) {
            snprintf(batt_strip, sizeof(batt_strip), "USB供电 %d%%", (int)p->soc_pct);
        } else if (p->current_ma != 0) {
            snprintf(batt_strip, sizeof(batt_strip), "电池 %d%% · %dmA",
                     (int)p->soc_pct, (int)p->current_ma);
        } else {
            snprintf(batt_strip, sizeof(batt_strip), "电池 %d%%", (int)p->soc_pct);
        }
    } else {
        snprintf(batt_strip, sizeof(batt_strip), "%s", p->on_battery ? "电池供电" : "USB供电");
    }
    sync_text(ui, GSP_MONITOR_BIND_BATT_STRIP_LABEL, c->batt_strip_label,
              sizeof(c->batt_strip_label), batt_strip);

    char q_pct_buf[16];
    if (s->quota_pct >= 0) {
        snprintf(q_pct_buf, sizeof(q_pct_buf), "%d%%", (int)s->quota_pct);
    } else {
        snprintf(q_pct_buf, sizeof(q_pct_buf), "%s", "--%");
    }
    sync_text(ui, GSP_MONITOR_BIND_QUOTA_PCT_LABEL, c->quota_pct_label,
              sizeof(c->quota_pct_label), q_pct_buf);
    sync_value(ui, GSP_MONITOR_BIND_QUOTA_BAR, &c->quota_bar,
               (s->quota_pct >= 0) ? s->quota_pct : 0);
    sync_text(ui, GSP_MONITOR_BIND_QUOTA_WIN_LABEL, c->quota_win_label,
              sizeof(c->quota_win_label), s->quota_window);
    sync_text(ui, GSP_MONITOR_BIND_QUOTA_RESET_LABEL, c->quota_reset_label,
              sizeof(c->quota_reset_label), s->quota_reset);
    sync_text(ui, GSP_MONITOR_BIND_QUOTA_SUB_LABEL, c->quota_sub_label,
              sizeof(c->quota_sub_label), s->quota_sub);

    char w_rst_buf[40];
    if (ctx->has_synced_once && s->weekly_reset_epoch > 0 && cur_epoch > 0) {
        app_agy_format_countdown(s->weekly_reset_epoch - cur_epoch, w_rst_buf, sizeof(w_rst_buf));
    } else {
        snprintf(w_rst_buf, sizeof(w_rst_buf), "%s", s->quota_weekly_reset);
    }
    sync_text(ui, GSP_MONITOR_BIND_QUOTA_WEEKLY_RESET_LABEL, c->quota_weekly_reset_label,
              sizeof(c->quota_weekly_reset_label), w_rst_buf);

    char sess_buf[24];
    if (s->active_sessions >= 0) {
        snprintf(sess_buf, sizeof(sess_buf), "活跃会话 %d", (int)s->active_sessions);
    } else {
        snprintf(sess_buf, sizeof(sess_buf), "%s", "活跃会话 --");
    }
    sync_text(ui, GSP_MONITOR_BIND_SESSIONS_LABEL, c->sessions_label,
              sizeof(c->sessions_label), sess_buf);
    sync_text(ui, GSP_MONITOR_BIND_MODEL_LABEL, c->model_label,
              sizeof(c->model_label), s->model);

    char ctx_buf[24];
    if (s->ctx_pct >= 0) {
        snprintf(ctx_buf, sizeof(ctx_buf), "上下文 %d%%", (int)s->ctx_pct);
    } else {
        snprintf(ctx_buf, sizeof(ctx_buf), "%s", "上下文 --%");
    }
    sync_text(ui, GSP_MONITOR_BIND_CTX_LABEL, c->ctx_label, sizeof(c->ctx_label), ctx_buf);
    sync_value(ui, GSP_MONITOR_BIND_CTX_BAR, &c->ctx_bar,
               (s->ctx_pct >= 0) ? s->ctx_pct : 0);
    sync_text(ui, GSP_MONITOR_BIND_WORKSPACE_LABEL, c->workspace_label,
              sizeof(c->workspace_label), s->workspace);

    sync_visible(ui, GSP_MONITOR_BIND_REFRESH_IDLE_VIS, &c->refresh_idle_vis, !ctx->syncing);
    sync_visible(ui, GSP_MONITOR_BIND_REFRESH_BUSY_VIS, &c->refresh_busy_vis, ctx->syncing);

    char bright_btn_buf[24];
    snprintf(bright_btn_buf, sizeof(bright_btn_buf), "亮度 %u%%", (unsigned)shown_user_bright);
    sync_text(ui, GSP_MONITOR_BIND_BRIGHT_BTN_LABEL, c->bright_btn_label,
              sizeof(c->bright_btn_label), bright_btn_buf);

    char auto_buf[40];
    const int shown_sec = (eff_interval > 0) ? (int)eff_interval : (int)s->auto_interval_sec;
    if (p->valid && p->on_battery && shown_mode == APP_AGY_PWR_MODE_ECO) {
        snprintf(auto_buf, sizeof(auto_buf), "续航 · 每 %d 秒同步", shown_sec);
    } else if (p->valid && p->on_battery && shown_mode == APP_AGY_PWR_MODE_AUTO) {
        snprintf(auto_buf, sizeof(auto_buf), "省电 · 每 %d 秒同步", shown_sec);
    } else {
        snprintf(auto_buf, sizeof(auto_buf), "每 %d 秒自动同步", shown_sec);
    }
    sync_text(ui, GSP_MONITOR_BIND_AUTO_LABEL, c->auto_label, sizeof(c->auto_label), auto_buf);

    char sync_buf[40];
    if (ctx->syncing) {
        snprintf(sync_buf, sizeof(sync_buf), "%s", "正在等待 Mac 响应...");
    } else if (ctx->sync_timed_out) {
        snprintf(sync_buf, sizeof(sync_buf), "%s", "同步超时，请检查 Mac");
    } else if (!ctx->has_synced_once) {
        snprintf(sync_buf, sizeof(sync_buf), "%s", "等待 Mac 同步...");
    } else if (is_offline) {
        snprintf(sync_buf, sizeof(sync_buf), "%s", "连接已断开，等待重连");
    } else {
        char sync_hm[10];
        app_agy_format_clock(s->epoch_sec, s->tz_offset_sec, sync_hm, NULL);
        const char *link_prefix = (ctx->active_link == APP_AGY_LINK_USB)
                                      ? "USB"
                                      : ((ctx->active_link == APP_AGY_LINK_WIFI) ? "WiFi" : "");
        if (link_prefix[0]) {
            snprintf(sync_buf, sizeof(sync_buf), "%s · 已同步 %s", link_prefix, sync_hm);
        } else {
            snprintf(sync_buf, sizeof(sync_buf), "已同步 %s", sync_hm);
        }
    }
    sync_text(ui, GSP_MONITOR_BIND_SYNC_LABEL, c->sync_label, sizeof(c->sync_label), sync_buf);

    sync_visible(ui, GSP_MONITOR_BIND_SETTINGS_OVERLAY_VIS, &c->settings_overlay_vis,
                 ctx->settings_open);

    const uint8_t slider_val = ctx->slider_dragging ? ctx->ui_brightness : shown_user_bright;
    char bright_val_buf[16];
    snprintf(bright_val_buf, sizeof(bright_val_buf), "%u%%", (unsigned)slider_val);
    sync_text(ui, GSP_MONITOR_BIND_BRIGHT_VAL_LABEL, c->bright_val_label,
              sizeof(c->bright_val_label), bright_val_buf);
    if (!ctx->slider_dragging) {
        sync_value(ui, GSP_MONITOR_BIND_BRIGHT_SLIDER, &c->bright_slider, (int32_t)slider_val);
    }

    sync_visible(ui, GSP_MONITOR_BIND_MODE_AUTO_ACTIVE_VIS, &c->mode_auto_active_vis,
                 shown_mode == APP_AGY_PWR_MODE_AUTO);
    sync_visible(ui, GSP_MONITOR_BIND_MODE_ECO_ACTIVE_VIS, &c->mode_eco_active_vis,
                 shown_mode == APP_AGY_PWR_MODE_ECO);
    sync_visible(ui, GSP_MONITOR_BIND_MODE_ALWAYS_ACTIVE_VIS, &c->mode_always_active_vis,
                 shown_mode == APP_AGY_PWR_MODE_ALWAYS);
    sync_text(ui, GSP_MONITOR_BIND_POWER_HINT_LABEL, c->power_hint_label,
              sizeof(c->power_hint_label), mode_hint_text(shown_mode));

    char batt_detail[96];
    if (!p->valid) {
        snprintf(batt_detail, sizeof(batt_detail), "%s", "供电检测中");
    } else if (p->soc_pct >= 0 && p->voltage_mv > 0) {
        const int v_whole = (int)(p->voltage_mv / 1000);
        const int v_frac = (int)((p->voltage_mv % 1000) / 10);
        if (!p->on_battery) {
            snprintf(batt_detail, sizeof(batt_detail), "%s · 电量 %d%% · %d.%02dV",
                     p->charging ? "USB充电" : "USB供电",
                     (int)p->soc_pct, v_whole, v_frac);
        } else if (p->tte_min > 0) {
            snprintf(batt_detail, sizeof(batt_detail), "电量 %d%% · %d.%02dV · %dmA · 约 %d 分钟",
                     (int)p->soc_pct, v_whole, v_frac, (int)p->current_ma, (int)p->tte_min);
        } else {
            snprintf(batt_detail, sizeof(batt_detail), "电量 %d%% · %d.%02dV · %dmA",
                     (int)p->soc_pct, v_whole, v_frac, (int)p->current_ma);
        }
    } else {
        snprintf(batt_detail, sizeof(batt_detail), "%s", p->on_battery ? "电池供电" : "USB供电");
    }
    sync_text(ui, GSP_MONITOR_BIND_BATT_DETAIL_LABEL, c->batt_detail_label,
              sizeof(c->batt_detail_label), batt_detail);
}

static void on_ui_timer(esp_gsp_handle_t ui, void *user_ctx)
{
    (void)ui;
    struct app_agy_ui *ctx = user_ctx;
    const uint64_t now_ms = read_uptime_ms(ctx);

    bool took_snap = false;

    lock_state(ctx);
    if (ctx->has_pending_snap) {
        ctx->active = ctx->pending_snap;
        ctx->active_link = ctx->pending_link;
        ctx->has_pending_snap = false;
        ctx->last_sync_uptime_ms = now_ms;
        ctx->has_synced_once = true;
        ctx->sync_timed_out = false;
        if (ctx->active.ack_refresh_seq >= ctx->refresh_seq || ctx->syncing) {
            ctx->syncing = false;
        }
        took_snap = true;
    }
    if (ctx->has_pending_pwr) {
        ctx->active_pwr = ctx->pending_pwr;
        ctx->has_pending_pwr = false;
        if (!ctx->slider_dragging) {
            ctx->ui_brightness = clamp_brightness_u8(ctx->active_pwr.user_brightness);
        }
        ctx->ui_mode = ctx->active_pwr.mode;
    }
    if (ctx->pending_refresh_req) {
        ctx->pending_refresh_req = false;
        ctx->syncing = true;
        ctx->sync_start_ms = now_ms;
        ctx->sync_timed_out = false;
    }
    unlock_state(ctx);

    if (ctx->syncing && !took_snap && (now_ms - ctx->sync_start_ms >= SYNC_BUSY_TIMEOUT_MS)) {
        lock_state(ctx);
        ctx->syncing = false;
        ctx->sync_timed_out = true;
        unlock_state(ctx);
    }

    render_ui(ctx, now_ms);
}

static void apply_ui_brightness(struct app_agy_ui *ctx, uint8_t pct, bool commit)
{
    ctx->ui_brightness = pct;
    if (ctx->active_pwr.valid) {
        ctx->active_pwr.user_brightness = pct;
        ctx->active_pwr.active_brightness = pct;
        ctx->active_pwr.dimmed = false;
    }
    if (ctx->callbacks.on_brightness_changed) {
        ctx->callbacks.on_brightness_changed(pct, commit, ctx->callbacks.user_ctx);
    }
    if (commit && ctx->callbacks.on_vibrate) {
        ctx->callbacks.on_vibrate(TAP_HAPTIC_MS, ctx->callbacks.user_ctx);
    }
}

static void apply_ui_power_mode(struct app_agy_ui *ctx, app_agy_pwr_mode_t mode)
{
    ctx->ui_mode = mode;
    if (ctx->active_pwr.valid) {
        ctx->active_pwr.mode = mode;
    }
    if (ctx->callbacks.on_power_mode_changed) {
        ctx->callbacks.on_power_mode_changed(mode, ctx->callbacks.user_ctx);
    }
    if (ctx->callbacks.on_vibrate) {
        ctx->callbacks.on_vibrate(TAP_HAPTIC_MS, ctx->callbacks.user_ctx);
    }
}

static void on_ui_event(esp_gsp_handle_t ui, const esp_gsp_event_t *event, void *user_ctx)
{
    (void)ui;
    struct app_agy_ui *ctx = user_ctx;
    if (!ctx || !event) {
        return;
    }

    if (ctx->callbacks.on_user_activity) {
        ctx->callbacks.on_user_activity(ctx->callbacks.user_ctx);
    }

    if (gsp_monitor_event_is_refresh_now(event)) {
        app_agy_ui_trigger_refresh(ctx);
    } else if (gsp_monitor_event_is_open_settings(event)) {
        ctx->settings_open = true;
        ctx->slider_dragging = false;
        if (ctx->callbacks.on_vibrate) {
            ctx->callbacks.on_vibrate(TAP_HAPTIC_MS, ctx->callbacks.user_ctx);
        }
    } else if (gsp_monitor_event_is_close_settings(event)) {
        ctx->settings_open = false;
        ctx->slider_dragging = false;
        if (ctx->callbacks.on_vibrate) {
            ctx->callbacks.on_vibrate(TAP_HAPTIC_MS, ctx->callbacks.user_ctx);
        }
    } else if (gsp_monitor_event_is_brightness_drag(event)) {
        const uint8_t pct = clamp_brightness_u8((int32_t)event->arg);
        ctx->slider_dragging = true;
        ctx->ui_brightness = pct;
    } else if (gsp_monitor_event_is_brightness_commit(event)) {
        const uint8_t pct = clamp_brightness_u8((int32_t)event->arg);
        ctx->slider_dragging = false;
        apply_ui_brightness(ctx, pct, true);
    } else if (gsp_monitor_event_is_bright_dec(event)) {
        ctx->slider_dragging = false;
        apply_ui_brightness(ctx, clamp_brightness_u8((int32_t)ctx->ui_brightness - 10), true);
    } else if (gsp_monitor_event_is_bright_inc(event)) {
        ctx->slider_dragging = false;
        apply_ui_brightness(ctx, clamp_brightness_u8((int32_t)ctx->ui_brightness + 10), true);
    } else if (gsp_monitor_event_is_bright_low(event)) {
        ctx->slider_dragging = false;
        apply_ui_brightness(ctx, 25U, true);
    } else if (gsp_monitor_event_is_bright_mid(event)) {
        ctx->slider_dragging = false;
        apply_ui_brightness(ctx, 60U, true);
    } else if (gsp_monitor_event_is_mode_auto(event)) {
        apply_ui_power_mode(ctx, APP_AGY_PWR_MODE_AUTO);
    } else if (gsp_monitor_event_is_mode_eco(event)) {
        apply_ui_power_mode(ctx, APP_AGY_PWR_MODE_ECO);
    } else if (gsp_monitor_event_is_mode_always(event)) {
        apply_ui_power_mode(ctx, APP_AGY_PWR_MODE_ALWAYS);
    } else if (gsp_monitor_event_is_sleep_now(event)) {
        ctx->settings_open = false;
        ctx->slider_dragging = false;
        if (ctx->callbacks.on_vibrate) {
            ctx->callbacks.on_vibrate(REFRESH_HAPTIC_MS, ctx->callbacks.user_ctx);
        }
        if (ctx->callbacks.on_sleep_requested) {
            ctx->callbacks.on_sleep_requested(ctx->callbacks.user_ctx);
        }
    }

    render_ui(ctx, read_uptime_ms(ctx));
}

esp_gsp_err_t app_agy_ui_create(esp_gsp_handle_t ui,
                                const app_agy_ui_callbacks_t *callbacks,
                                app_agy_ui_handle_t *out_handle)
{
    if (!ui || !out_handle) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    *out_handle = NULL;

    struct app_agy_ui *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        return ESP_GSP_ERR_NO_MEM;
    }
    ctx->ui = ui;
    if (callbacks) {
        ctx->callbacks = *callbacks;
    }
    ctx->ui_brightness = BRIGHTNESS_DEFAULT_PCT;
    ctx->ui_mode = APP_AGY_PWR_MODE_AUTO;
#ifdef ESP_PLATFORM
    portMUX_INITIALIZE(&ctx->lock);
#endif
    app_agy_snapshot_init(&ctx->active);
    seed_render_cache(&ctx->cache);

    ctx->timer = esp_gsp_timer_create(ui, UI_TIMER_PERIOD_MS, on_ui_timer, ctx);
    if (!ctx->timer) {
        free(ctx);
        return ESP_GSP_ERR_NO_MEM;
    }

    const esp_gsp_err_t err = esp_gsp_on_event(ui, on_ui_event, ctx);
    if (err != ESP_GSP_OK) {
        (void)esp_gsp_timer_delete(ui, ctx->timer);
        free(ctx);
        return err;
    }

    render_ui(ctx, read_uptime_ms(ctx));
    *out_handle = ctx;
    return ESP_GSP_OK;
}

esp_gsp_err_t app_agy_ui_destroy(app_agy_ui_handle_t *handle)
{
    if (!handle) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    struct app_agy_ui *ctx = *handle;
    if (!ctx) {
        return ESP_GSP_OK;
    }
    (void)esp_gsp_on_event(ctx->ui, NULL, NULL);
    if (ctx->timer) {
        (void)esp_gsp_timer_delete(ctx->ui, ctx->timer);
    }
    free(ctx);
    *handle = NULL;
    return ESP_GSP_OK;
}

void app_agy_ui_submit_sync(app_agy_ui_handle_t handle,
                            const app_agy_snapshot_t *snap,
                            app_agy_link_t link)
{
    if (!handle || !snap || !snap->valid) {
        return;
    }
    lock_state(handle);
    handle->pending_snap = *snap;
    handle->pending_link = link;
    handle->has_pending_snap = true;
    unlock_state(handle);
}

void app_agy_ui_submit_power_state(app_agy_ui_handle_t handle,
                                   const app_agy_power_state_t *state)
{
    if (!handle || !state) {
        return;
    }
    lock_state(handle);
    handle->pending_pwr = *state;
    handle->has_pending_pwr = true;
    unlock_state(handle);
}

void app_agy_ui_trigger_refresh(app_agy_ui_handle_t handle)
{
    if (!handle) {
        return;
    }
    lock_state(handle);
    handle->refresh_seq++;
    handle->pending_refresh_req = true;
    unlock_state(handle);

    if (handle->callbacks.on_refresh_requested) {
        handle->callbacks.on_refresh_requested(handle->callbacks.user_ctx);
    }
    if (handle->callbacks.on_vibrate) {
        handle->callbacks.on_vibrate(REFRESH_HAPTIC_MS, handle->callbacks.user_ctx);
    }
}

void app_agy_ui_get_poll_state(app_agy_ui_handle_t handle,
                               uint32_t *out_refresh_seq,
                               bool *out_syncing)
{
    if (!handle) {
        if (out_refresh_seq) {
            *out_refresh_seq = 0;
        }
        if (out_syncing) {
            *out_syncing = false;
        }
        return;
    }
    lock_state(handle);
    const uint32_t seq = handle->refresh_seq;
    const bool syncing = handle->syncing || handle->pending_refresh_req;
    unlock_state(handle);

    if (out_refresh_seq) {
        *out_refresh_seq = seq;
    }
    if (out_syncing) {
        *out_syncing = syncing;
    }
}
