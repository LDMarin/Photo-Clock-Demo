## Clock HUD & Web Uploader

Displays a top-band SNTP digital clock HUD (`172×36`) above the photo slideshow on the Waveshare ESP32-C5-LCD-1.47 (`ST7789V3`, `172×320`) without external PSRAM or LVGL.

### Clock HUD (`ui_clock_hud`)

- **Rendering:** Direct RGB565 internal-RAM drawing (`MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA`, 64-byte aligned) using a built-in `5×7` glyph blitter, `HH:MM`, `MMM DD` pill, and a network status dot (gray offline, amber syncing, green synced).
- **Framing & SPI safety:** `slideshow.c` clips JPEG strips overlapping `y < 36` in `lcd_strip_cb()`, keeping the HUD steady across photo swaps while serializing bus access with `bsp_spi_lock()` and `bsp_lcd_wait_trans_done()`.
- **Timezone & sync:** Defaults to `CST6` (UTC-6, no DST) and starts SNTP on `IP_EVENT_STA_GOT_IP` via `net_web.c`.
- **Memory headroom:** Observed ~56 KB free internal RAM after decoding `172×320` baseline JPEGs from `/sdcard/photos`.

### Web Uploader & Control (`net_web`)

- **Access:** Runs in `WIFI_MODE_APSTA` with SoftAP `PhotoClock-C5` (`192.168.4.1`) and HTTP server (`/` uploader UI).
- **Photo format:** Client-side canvas crops uploads to `172×320` baseline JPEGs (`POST /api/upload?name=...`, up to 512 KB) before atomic rename on `/sdcard/photos`; also supports `/api/photos`, `/api/photos/clear`, and `/api/status`.
- **Wi-Fi persistence:** Saves/clears STA credentials in NVS (`POST` / `DELETE /api/wifi`) and resets the HUD status dot to offline on disconnect or credential clear.

### Known Limitations

- **No-SD mode:** When `/sdcard` is not mounted, `slideshow_task` does not start, so periodic `ui_clock_hud_tick()` calls require a separate timer or task for live updates.
- **Photo sizing:** Non-`172×320` or failed JPEG probes are skipped by `slideshow_task`.
