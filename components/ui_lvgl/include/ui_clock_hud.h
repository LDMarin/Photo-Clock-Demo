#pragma once

#include <stdbool.h>
#include "esp_err.h"

struct esp_lcd_panel_t;
typedef struct esp_lcd_panel_t *esp_lcd_panel_handle_t;

#ifdef __cplusplus
extern "C"
{
#endif

    typedef enum
    {
        UI_CLOCK_NET_OFFLINE = 0,
        UI_CLOCK_NET_SYNCING,
        UI_CLOCK_NET_SYNCED,
    } ui_clock_net_state_t;

    void ui_clock_hud_set_panel(esp_lcd_panel_handle_t panel);
    esp_err_t ui_clock_hud_init(void);
    void ui_clock_hud_start_sntp_if_needed(void);
    void ui_clock_hud_set_net_state(ui_clock_net_state_t state);
    void ui_clock_hud_tick(void);
    void ui_clock_hud_raise_or_redraw(void);

#ifdef __cplusplus
}
#endif