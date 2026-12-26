#include "esp_err.h"
#include "ui_clock_hud.h"

esp_err_t ui_lvgl_init(void)
{
    return ui_clock_hud_init();
}

void ui_lvgl_on_sta_got_ip(void)
{
    ui_clock_hud_set_net_state(UI_CLOCK_NET_SYNCING);
    ui_clock_hud_start_sntp_if_needed();
}

void ui_lvgl_on_sta_disconnected(void)
{
    ui_clock_hud_set_net_state(UI_CLOCK_NET_OFFLINE);
}

void ui_lvgl_tick(void)
{
    ui_clock_hud_tick();
}

void ui_lvgl_redraw_overlay(void)
{
    ui_clock_hud_raise_or_redraw();
}