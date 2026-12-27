#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "bsp_c5_lcd.h"
#include "media_store.h"
#include "net_web.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "ui_clock_hud.h"

static const char *TAG = "net_web";

static net_web_config_t s_cfg;
static httpd_handle_t s_server = NULL;
static EventGroupHandle_t s_wifi_events = NULL;
static bool s_sta_connected = false;
static uint32_t s_interval_ms = 8000;
static bool s_shuffle = false;

static char s_sta_ip[16] = "0.0.0.0";
static char s_saved_ssid[33] = {0};
static int s_sta_retry = 0;

static char s_display_mode[16] = "slideshow";
static char s_static_photo[96] = {0};

#define STA_MAX_RETRY 5
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT BIT1
#define WIFI_NVS_NS "wifi_cfg"
#define DISPLAY_NVS_NS "display_cfg"

static const char INDEX_HTML[] =
    "<!doctype html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>PhotoClock C5</title><style>body{font-family:sans-serif;max-width:520px;margin:24px auto;padding:0 12px}"
    "button,input{margin:6px 0;padding:8px}</style></head><body>"
    "<h3>PhotoClock C5 Uploader (172x320)</h3>"
    "<input id='file' type='file' accept='image/*'><br>"
    "<button id='send'>Crop & Upload</button><pre id='log'></pre>"
    "<script>"
    "const log=(m)=>document.getElementById('log').textContent+=m+'\\n';"
    "document.getElementById('send').onclick=async()=>{"
    " const f=document.getElementById('file').files[0]; if(!f) return;"
    " const img=new Image(); img.src=URL.createObjectURL(f); await img.decode();"
    " const c=document.createElement('canvas'); c.width=172; c.height=320;"
    " const ctx=c.getContext('2d'); const sc=Math.max(172/img.width,320/img.height);"
    " const w=img.width*sc, h=img.height*sc;"
    " ctx.drawImage(img,(172-w)/2,(320-h)/2,w,h);"
    " const blob=await new Promise(r=>c.toBlob(r,'image/jpeg',0.85));"
    " const name=(f.name.replace(/[^a-zA-Z0-9._-]/g,'_').replace(/\\.[^.]+$/,'')||'img')+'.jpg';"
    " const res=await fetch('/api/upload?name='+encodeURIComponent(name),{method:'POST',body:blob});"
    " log(res.status+' '+await res.text());"
    "};"
    "</script></body></html>";

static void sanitize_name(const char *in, char *out, size_t out_sz)
{
    size_t j = 0;
    for (size_t i = 0; in[i] && j + 1 < out_sz; i++)
    {
        char c = in[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        out[j++] = ok ? c : '_';
    }
    out[j] = '\0';
    if (j == 0 || strcmp(out, ".") == 0 || strcmp(out, "..") == 0)
    {
        snprintf(out, out_sz, "upload.jpg");
    }
}

static bool has_jpeg_ext_web(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot)
        return false;
    return (strcasecmp(dot, ".jpg") == 0) || (strcasecmp(dot, ".jpeg") == 0);
}

static bool is_safe_photo_name(const char *name)
{
    if (!name || name[0] == '\0' || name[0] == '.' || strncmp(name, "._", 2) == 0)
        return false;
    if (strstr(name, "..") || strchr(name, '/') || strchr(name, '\\'))
        return false;
    return has_jpeg_ext_web(name);
}

static void set_cors_headers(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Methods", "GET, POST, DELETE, OPTIONS");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");
}

static esp_err_t options_handler(httpd_req_t *req)
{
    set_cors_headers(req);
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t favicon_get_handler(httpd_req_t *req)
{
    set_cors_headers(req);
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t ensure_nvs_ready(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    return err;
}

static esp_err_t save_wifi_nvs(const char *ssid, const char *pass)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(WIFI_NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK)
        return err;
    err = nvs_set_str(h, "ssid", ssid);
    if (err == ESP_OK)
        err = nvs_set_str(h, "pass", pass ? pass : "");
    if (err == ESP_OK)
        err = nvs_commit(h);
    nvs_close(h);
    return err;
}

static bool apply_saved_sta_config(bool reconnect)
{
    nvs_handle_t h;
    if (nvs_open(WIFI_NVS_NS, NVS_READONLY, &h) != ESP_OK)
        return false;

    wifi_config_t sta_cfg = {0};
    size_t ssid_len = sizeof(sta_cfg.sta.ssid);
    size_t pass_len = sizeof(sta_cfg.sta.password);
    esp_err_t err = nvs_get_str(h, "ssid", (char *)sta_cfg.sta.ssid, &ssid_len);
    if (err != ESP_OK || sta_cfg.sta.ssid[0] == '\0')
    {
        nvs_close(h);
        return false;
    }
    if (nvs_get_str(h, "pass", (char *)sta_cfg.sta.password, &pass_len) != ESP_OK)
    {
        sta_cfg.sta.password[0] = '\0';
    }
    nvs_close(h);

    sta_cfg.sta.threshold.authmode =
        (sta_cfg.sta.password[0] != '\0') ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    strlcpy(s_saved_ssid, (char *)sta_cfg.sta.ssid, sizeof(s_saved_ssid));

    err = esp_wifi_set_config(WIFI_IF_STA, &sta_cfg);
    if (err != ESP_OK)
    {
        ESP_LOGW(TAG, "esp_wifi_set_config(STA) failed: %s", esp_err_to_name(err));
        return false;
    }

    if (reconnect)
    {
        esp_err_t derr = esp_wifi_disconnect();
        if (derr != ESP_OK && derr != ESP_ERR_WIFI_NOT_STARTED)
        {
            ESP_LOGW(TAG, "esp_wifi_disconnect: %s", esp_err_to_name(derr));
        }
        esp_err_t cerr = esp_wifi_connect();
        if (cerr != ESP_OK)
        {
            ESP_LOGW(TAG, "esp_wifi_connect: %s", esp_err_to_name(cerr));
        }
    }
    return true;
}

static void load_display_nvs(void)
{
    nvs_handle_t h;
    if (nvs_open(DISPLAY_NVS_NS, NVS_READONLY, &h) != ESP_OK)
        return;

    char mode[16] = {0};
    size_t len = sizeof(mode);
    if (nvs_get_str(h, "mode", mode, &len) == ESP_OK &&
        (strcmp(mode, "slideshow") == 0 || strcmp(mode, "static") == 0))
    {
        strlcpy(s_display_mode, mode, sizeof(s_display_mode));
    }

    char photo[96] = {0};
    len = sizeof(photo);
    if (nvs_get_str(h, "static_photo", photo, &len) == ESP_OK &&
        (photo[0] == '\0' || is_safe_photo_name(photo)))
    {
        strlcpy(s_static_photo, photo, sizeof(s_static_photo));
    }
    nvs_close(h);
}

static esp_err_t save_display_nvs(const char *mode, const char *photo)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(DISPLAY_NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK)
        return err;
    err = nvs_set_str(h, "mode", mode);
    if (err == ESP_OK)
        err = nvs_set_str(h, "static_photo", photo ? photo : "");
    if (err == ESP_OK)
        err = nvs_commit(h);
    nvs_close(h);
    return err;
}

static bool json_extract_str(const char *body, const char *key, char *out, size_t out_sz)
{
    char pat[48];
    int n = snprintf(pat, sizeof(pat), "\"%s\"", key);
    if (n <= 0 || (size_t)n >= sizeof(pat))
        return false;
    const char *p = strstr(body, pat);
    if (!p)
        return false;
    p = strchr(p + n, ':');
    if (!p)
        return false;
    p = strchr(p, '"');
    if (!p)
        return false;
    p++;

    size_t i = 0;
    while (*p && *p != '"' && i + 1 < out_sz)
    {
        if (*p == '\\' && p[1])
            p++;
        out[i++] = *p++;
    }
    out[i] = '\0';
    return (*p == '"');
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START)
    {
        ui_clock_hud_set_net_state(UI_CLOCK_NET_OFFLINE);
        ui_clock_hud_raise_or_redraw();
        if (s_saved_ssid[0] != '\0')
        {
            esp_wifi_connect();
        }
    }
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED)
    {
        s_sta_connected = false;
        snprintf(s_sta_ip, sizeof(s_sta_ip), "0.0.0.0");
        ui_clock_hud_set_net_state(UI_CLOCK_NET_OFFLINE);
        ui_clock_hud_raise_or_redraw();
        if (s_saved_ssid[0] != '\0' && s_sta_retry < STA_MAX_RETRY)
        {
            s_sta_retry++;
            ESP_LOGW(TAG, "STA disconnected, retry %d/%d", s_sta_retry, STA_MAX_RETRY);
            esp_wifi_connect();
        }
        if (s_wifi_events)
            xEventGroupSetBits(s_wifi_events, WIFI_FAIL_BIT);
    }
    else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP)
    {
        s_sta_retry = 0;
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        s_sta_connected = true;
        snprintf(s_sta_ip, sizeof(s_sta_ip), IPSTR, IP2STR(&ev->ip_info.ip));
        ESP_LOGI(TAG, "STA IP: %s", s_sta_ip);
        ui_clock_hud_set_net_state(UI_CLOCK_NET_SYNCING);
        ui_clock_hud_start_sntp_if_needed();
        ui_clock_hud_raise_or_redraw();
        if (s_wifi_events)
            xEventGroupSetBits(s_wifi_events, WIFI_CONNECTED_BIT);
    }
}

static esp_err_t root_get_handler(httpd_req_t *req)
{
    set_cors_headers(req);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, INDEX_HTML, strlen(INDEX_HTML));
}

static esp_err_t status_get_handler(httpd_req_t *req)
{
    char buf[288];
    size_t free_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t max_blk = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    int n = snprintf(buf, sizeof(buf),
                     "{\"sta\":%s,\"sta_ip\":\"%s\",\"interval_ms\":%u,\"shuffle\":%s,\"heap_free\":%u,\"heap_max_block\":%u}",
                     s_sta_connected ? "true" : "false",
                     s_sta_ip,
                     (unsigned)s_interval_ms,
                     s_shuffle ? "true" : "false",
                     (unsigned)free_int,
                     (unsigned)max_blk);
    set_cors_headers(req);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, buf, n);
}

static esp_err_t display_post_handler(httpd_req_t *req)
{
    set_cors_headers(req);
    if (req->content_len <= 0 || req->content_len > 256)
    {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid payload");
        return ESP_FAIL;
    }

    char body[257] = {0};
    int r = httpd_req_recv(req, body, req->content_len);
    if (r <= 0)
    {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Read failed");
        return ESP_FAIL;
    }

    char mode[16] = {0};
    char photo[96] = {0};
    if (!json_extract_str(body, "mode", mode, sizeof(mode)) ||
        (strcmp(mode, "slideshow") != 0 && strcmp(mode, "static") != 0))
    {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "mode must be slideshow or static");
        return ESP_FAIL;
    }

    json_extract_str(body, "static_photo", photo, sizeof(photo));
    if (photo[0] != '\0' && !is_safe_photo_name(photo))
    {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid static_photo name");
        return ESP_FAIL;
    }

    if (save_display_nvs(mode, photo) != ESP_OK)
    {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "NVS save failed");
        return ESP_FAIL;
    }

    strlcpy(s_display_mode, mode, sizeof(s_display_mode));
    strlcpy(s_static_photo, photo, sizeof(s_static_photo));

    if (s_cfg.on_display_changed)
    {
        net_web_display_mode_t m =
            (strcmp(s_display_mode, "static") == 0) ? NET_WEB_DISPLAY_STATIC
                                                    : NET_WEB_DISPLAY_SLIDESHOW;
        s_cfg.on_display_changed(m, s_static_photo, s_cfg.user_ctx);
    }

    char resp[192];
    int n = snprintf(resp, sizeof(resp),
                     "{\"ok\":true,\"mode\":\"%s\",\"static_photo\":\"%s\",\"fallback\":\"black\"}",
                     s_display_mode, s_static_photo);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, resp, n);
}

static esp_err_t wifi_get_handler(httpd_req_t *req)
{
    char resp[192];
    set_cors_headers(req);
    httpd_resp_set_type(req, "application/json");
    int n = snprintf(resp, sizeof(resp),
                     "{\"configured\":%s,\"ssid\":\"%s\",\"connected\":%s,\"ip\":\"%s\"}",
                     s_saved_ssid[0] ? "true" : "false",
                     s_saved_ssid,
                     s_sta_connected ? "true" : "false",
                     s_sta_ip);
    return httpd_resp_send(req, resp, n);
}

static esp_err_t wifi_post_handler(httpd_req_t *req)
{
    set_cors_headers(req);
    if (req->content_len <= 0 || req->content_len > 256)
    {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid payload");
        return ESP_FAIL;
    }
    char body[257] = {0};
    int r = httpd_req_recv(req, body, req->content_len);
    if (r <= 0)
    {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Read failed");
        return ESP_FAIL;
    }

    char ssid[33] = {0}, pass[65] = {0};
    if (!json_extract_str(body, "ssid", ssid, sizeof(ssid)) || ssid[0] == '\0')
    {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing ssid");
        return ESP_FAIL;
    }
    json_extract_str(body, "password", pass, sizeof(pass));

    if (save_wifi_nvs(ssid, pass) != ESP_OK)
    {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "NVS save failed");
        return ESP_FAIL;
    }
    strlcpy(s_saved_ssid, ssid, sizeof(s_saved_ssid));
    s_sta_connected = false;
    snprintf(s_sta_ip, sizeof(s_sta_ip), "0.0.0.0");
    ui_clock_hud_set_net_state(UI_CLOCK_NET_OFFLINE);
    ui_clock_hud_raise_or_redraw();

    wifi_config_t sta_cfg = {0};
    strlcpy((char *)sta_cfg.sta.ssid, ssid, sizeof(sta_cfg.sta.ssid));
    strlcpy((char *)sta_cfg.sta.password, pass, sizeof(sta_cfg.sta.password));
    sta_cfg.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    esp_wifi_set_config(WIFI_IF_STA, &sta_cfg);

    esp_err_t derr = esp_wifi_disconnect();
    if (derr != ESP_OK && derr != ESP_ERR_WIFI_NOT_STARTED)
    {
        ESP_LOGW(TAG, "esp_wifi_disconnect: %s", esp_err_to_name(derr));
    }
    s_sta_retry = 0;
    esp_wifi_connect();

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t wifi_delete_handler(httpd_req_t *req)
{
    set_cors_headers(req);

    nvs_handle_t h;
    esp_err_t err = nvs_open(WIFI_NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK)
    {
        err = nvs_erase_all(h);
        if (err == ESP_OK)
            err = nvs_commit(h);
        nvs_close(h);
    }

    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND)
    {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "NVS clear failed");
        return ESP_FAIL;
    }

    s_saved_ssid[0] = '\0';
    s_sta_connected = false;
    snprintf(s_sta_ip, sizeof(s_sta_ip), "0.0.0.0");
    ui_clock_hud_set_net_state(UI_CLOCK_NET_OFFLINE);
    ui_clock_hud_raise_or_redraw();

    wifi_config_t empty_sta = {0};
    esp_wifi_set_config(WIFI_IF_STA, &empty_sta);
    s_sta_retry = 0;
    esp_err_t derr = esp_wifi_disconnect();
    if (derr != ESP_OK && derr != ESP_ERR_WIFI_NOT_STARTED)
    {
        ESP_LOGW(TAG, "esp_wifi_disconnect on clear: %s", esp_err_to_name(derr));
    }

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true,\"cleared\":true}");
}

static esp_err_t photo_get_handler(httpd_req_t *req)
{
    set_cors_headers(req);

    char query[160] = {0};
    char raw_name[96] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
        httpd_query_key_value(query, "name", raw_name, sizeof(raw_name)) != ESP_OK ||
        !is_safe_photo_name(raw_name))
    {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid photo name");
        return ESP_FAIL;
    }

    char *full = malloc(512);
    uint8_t *buf = malloc(2048);
    if (!full || !buf)
    {
        free(full);
        free(buf);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No RAM");
        return ESP_FAIL;
    }

    int plen = snprintf(full, 512, "%s/%s", s_cfg.photo_dir, raw_name);
    if (plen <= 0 || plen >= 512)
    {
        free(full);
        free(buf);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Path too long");
        return ESP_FAIL;
    }

    if (!bsp_spi_lock(pdMS_TO_TICKS(3000)))
    {
        free(full);
        free(buf);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "SPI busy");
        return ESP_FAIL;
    }

    FILE *fp = fopen(full, "rb");
    if (!fp)
    {
        bsp_spi_unlock();
        free(full);
        free(buf);
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not found");
        return ESP_FAIL;
    }

    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    esp_err_t send_err = ESP_OK;
    while (true)
    {
        size_t n = fread(buf, 1, 2048, fp);
        if (n > 0)
        {
            send_err = httpd_resp_send_chunk(req, (const char *)buf, (ssize_t)n);
            if (send_err != ESP_OK)
                break;
        }
        if (n < 2048)
            break;
    }

    fclose(fp);
    bsp_spi_unlock();
    free(full);
    free(buf);

    if (send_err == ESP_OK)
    {
        httpd_resp_send_chunk(req, NULL, 0);
    }
    return send_err;
}

static esp_err_t photos_get_handler(httpd_req_t *req)
{
    set_cors_headers(req);
    httpd_resp_set_type(req, "application/json");

    if (!bsp_spi_lock(pdMS_TO_TICKS(3000)))
    {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "SPI busy");
        return ESP_FAIL;
    }

    DIR *dir = opendir(s_cfg.photo_dir);
    if (!dir)
    {
        bsp_spi_unlock();
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "opendir failed");
        return ESP_FAIL;
    }

    httpd_resp_sendstr_chunk(req, "[");
    bool first = true;
    struct dirent *ent;

    char *full = malloc(512);
    char *json_item = malloc(576);
    if (!full || !json_item)
    {
        free(full);
        free(json_item);
        closedir(dir);
        bsp_spi_unlock();
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No RAM");
        return ESP_FAIL;
    }

    while ((ent = readdir(dir)) != NULL)
    {
        if (ent->d_name[0] == '.' || strncmp(ent->d_name, "._", 2) == 0)
            continue;
        if (!has_jpeg_ext_web(ent->d_name))
            continue;

        struct stat st = {0};
        int plen = snprintf(full, 512, "%s/%s", s_cfg.photo_dir, ent->d_name);
        long sz = (plen > 0 && plen < 512 && stat(full, &st) == 0)
                      ? (long)st.st_size
                      : -1;

        int n = snprintf(json_item, 576,
                         "%s{\"name\":\"%s\",\"size\":%ld}",
                         first ? "" : ",", ent->d_name, sz);
        if (n > 0 && n < 576)
        {
            first = false;
            httpd_resp_send_chunk(req, json_item, n);
        }
    }

    free(full);
    free(json_item);
    closedir(dir);
    bsp_spi_unlock();

    httpd_resp_send_chunk(req, "]", 1);
    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t photos_clear_post_handler(httpd_req_t *req)
{
    set_cors_headers(req);

    if (!bsp_spi_lock(pdMS_TO_TICKS(5000)))
    {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "SPI busy");
        return ESP_FAIL;
    }

    DIR *dir = opendir(s_cfg.photo_dir);
    if (!dir)
    {
        bsp_spi_unlock();
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "opendir failed");
        return ESP_FAIL;
    }

    char *full = malloc(512);
    int deleted = 0;
    int failed = 0;
    struct dirent *ent;

    while ((ent = readdir(dir)) != NULL)
    {
        if (ent->d_name[0] == '.' || strncmp(ent->d_name, "._", 2) == 0)
            continue;
        if (!has_jpeg_ext_web(ent->d_name))
            continue;

        if (full)
        {
            int plen = snprintf(full, 512, "%s/%s", s_cfg.photo_dir, ent->d_name);
            if (plen > 0 && plen < 512 && unlink(full) == 0)
                deleted++;
            else
                failed++;
        }
        else
        {
            failed++;
        }
    }

    closedir(dir);
    bsp_spi_unlock();
    free(full);

    if (deleted > 0 && s_cfg.on_photos_changed)
    {
        s_cfg.on_photos_changed(s_cfg.user_ctx);
    }

    char resp[128];
    int n = snprintf(resp, sizeof(resp), "{\"ok\":true,\"deleted\":%d,\"failed\":%d}", deleted, failed);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, resp, n);
}

static esp_err_t photos_delete_handler(httpd_req_t *req)
{
    set_cors_headers(req);

    char query[160] = {0};
    char raw_name[96] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
        httpd_query_key_value(query, "name", raw_name, sizeof(raw_name)) != ESP_OK)
    {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing name");
        return ESP_FAIL;
    }

    if (strstr(raw_name, "..") || strchr(raw_name, '/') || strchr(raw_name, '\\'))
    {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid name");
        return ESP_FAIL;
    }

    char clean[96];
    sanitize_name(raw_name, clean, sizeof(clean));

    char full[220];
    snprintf(full, sizeof(full), "%s/%s", s_cfg.photo_dir, clean);

    if (!bsp_spi_lock(pdMS_TO_TICKS(3000)))
    {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "SPI busy");
        return ESP_FAIL;
    }
    int rc = unlink(full);
    bsp_spi_unlock();

    if (rc != 0)
    {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not found");
        return ESP_FAIL;
    }

    if (s_cfg.on_photos_changed)
    {
        s_cfg.on_photos_changed(s_cfg.user_ctx);
    }

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t upload_post_handler(httpd_req_t *req)
{
    set_cors_headers(req);
    if (req->content_len <= 0 || req->content_len > (512 * 1024))
    {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JPEG size");
        return ESP_FAIL;
    }

    char raw_name[64] = "upload.jpg";
    char query[96] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK)
    {
        char val[64] = {0};
        if (httpd_query_key_value(query, "name", val, sizeof(val)) == ESP_OK)
        {
            sanitize_name(val, raw_name, sizeof(raw_name));
        }
    }

    char tmp_path[160];
    char final_path[160];
    snprintf(tmp_path, sizeof(tmp_path), "%s/.tmp_upload.jpg", s_cfg.photo_dir);
    snprintf(final_path, sizeof(final_path), "%s/%s", s_cfg.photo_dir, raw_name);

    uint8_t *buf = malloc(2048);
    if (!buf)
    {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No RAM");
        return ESP_FAIL;
    }

    if (!bsp_spi_lock(pdMS_TO_TICKS(5000)))
    {
        free(buf);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "SPI busy");
        return ESP_FAIL;
    }

    FILE *fp = fopen(tmp_path, "wb");
    if (!fp)
    {
        bsp_spi_unlock();
        free(buf);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Open failed");
        return ESP_FAIL;
    }

    int remaining = req->content_len;
    bool io_ok = true;
    while (remaining > 0)
    {
        int to_read = remaining > 2048 ? 2048 : remaining;
        int r = httpd_req_recv(req, (char *)buf, to_read);
        if (r <= 0)
        {
            if (r == HTTPD_SOCK_ERR_TIMEOUT)
                continue;
            io_ok = false;
            break;
        }
        if (fwrite(buf, 1, (size_t)r, fp) != (size_t)r)
        {
            io_ok = false;
            break;
        }
        remaining -= r;
    }
    fclose(fp);
    free(buf);

    if (!io_ok)
    {
        unlink(tmp_path);
        bsp_spi_unlock();
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Write failed");
        return ESP_FAIL;
    }
    bsp_spi_unlock();

    /* media_store_probe_jpeg() acquires bsp_spi_lock() internally */
    media_image_info_t info = {0};
    esp_err_t perr = media_store_probe_jpeg(tmp_path, &info);
    if (perr != ESP_OK || info.width != BSP_LCD_H_RES || info.height != BSP_LCD_V_RES)
    {
        if (bsp_spi_lock(pdMS_TO_TICKS(2000)))
        {
            unlink(tmp_path);
            bsp_spi_unlock();
        }
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Must be 172x320 baseline JPEG");
        return ESP_FAIL;
    }

    if (!bsp_spi_lock(pdMS_TO_TICKS(5000)))
    {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "SPI busy");
        return ESP_FAIL;
    }
    unlink(final_path);
    if (rename(tmp_path, final_path) != 0)
    {
        unlink(tmp_path);
        bsp_spi_unlock();
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Rename failed");
        return ESP_FAIL;
    }
    bsp_spi_unlock();

    if (s_cfg.on_photos_changed)
    {
        s_cfg.on_photos_changed(s_cfg.user_ctx);
    }

    httpd_resp_sendstr(req, "OK");
    return ESP_OK;
}

esp_err_t net_web_start(const net_web_config_t *cfg)
{
    if (!cfg || !cfg->photo_dir)
        return ESP_ERR_INVALID_ARG;
    s_cfg = *cfg;
    s_interval_ms = cfg->default_interval_ms ? cfg->default_interval_ms : 8000;
    s_shuffle = cfg->default_shuffle;

    ESP_ERROR_CHECK(ensure_nvs_ready());
    load_display_nvs();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_wifi_events = xEventGroupCreate();

    esp_netif_create_default_wifi_ap();
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wcfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));

    wifi_config_t ap_cfg = {0};
    snprintf((char *)ap_cfg.ap.ssid, sizeof(ap_cfg.ap.ssid), "%s",
             cfg->ap_ssid ? cfg->ap_ssid : "PhotoClock-C5");
    ap_cfg.ap.max_connection = 4;
    ap_cfg.ap.authmode = WIFI_AUTH_OPEN;
    if (cfg->ap_pass && strlen(cfg->ap_pass) >= 8)
    {
        snprintf((char *)ap_cfg.ap.password, sizeof(ap_cfg.ap.password), "%s", cfg->ap_pass);
        ap_cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
    }

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
    apply_saved_sta_config(false);
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_band_mode(WIFI_BAND_MODE_2G_ONLY));
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

    httpd_config_t hcfg = HTTPD_DEFAULT_CONFIG();
    hcfg.stack_size = 6144;
    hcfg.max_uri_handlers = 20;
    ESP_ERROR_CHECK(httpd_start(&s_server, &hcfg));

    httpd_uri_t u_root = {.uri = "/", .method = HTTP_GET, .handler = root_get_handler};
    httpd_uri_t u_favicon = {.uri = "/favicon.ico", .method = HTTP_GET, .handler = favicon_get_handler};
    httpd_uri_t u_status = {.uri = "/api/status", .method = HTTP_GET, .handler = status_get_handler};
    httpd_uri_t u_display_post = {.uri = "/api/display", .method = HTTP_POST, .handler = display_post_handler};
    httpd_uri_t u_display_opt = {.uri = "/api/display", .method = HTTP_OPTIONS, .handler = options_handler};
    httpd_uri_t u_wifi_get = {.uri = "/api/wifi", .method = HTTP_GET, .handler = wifi_get_handler};
    httpd_uri_t u_wifi_post = {.uri = "/api/wifi", .method = HTTP_POST, .handler = wifi_post_handler};
    httpd_uri_t u_wifi_del = {.uri = "/api/wifi", .method = HTTP_DELETE, .handler = wifi_delete_handler};
    httpd_uri_t u_wifi_opt = {.uri = "/api/wifi", .method = HTTP_OPTIONS, .handler = options_handler};
    httpd_uri_t u_photo_get = {.uri = "/api/photo", .method = HTTP_GET, .handler = photo_get_handler};
    httpd_uri_t u_photo_opt = {.uri = "/api/photo", .method = HTTP_OPTIONS, .handler = options_handler};
    httpd_uri_t u_photos_get = {.uri = "/api/photos", .method = HTTP_GET, .handler = photos_get_handler};
    httpd_uri_t u_photos_del = {.uri = "/api/photos", .method = HTTP_DELETE, .handler = photos_delete_handler};
    httpd_uri_t u_photos_opt = {.uri = "/api/photos", .method = HTTP_OPTIONS, .handler = options_handler};
    httpd_uri_t u_photos_clear = {.uri = "/api/photos/clear", .method = HTTP_POST, .handler = photos_clear_post_handler};
    httpd_uri_t u_photos_clear_opt = {.uri = "/api/photos/clear", .method = HTTP_OPTIONS, .handler = options_handler};
    httpd_uri_t u_upload = {.uri = "/api/upload", .method = HTTP_POST, .handler = upload_post_handler};
    httpd_uri_t u_upload_opt = {.uri = "/api/upload", .method = HTTP_OPTIONS, .handler = options_handler};

    httpd_register_uri_handler(s_server, &u_root);
    httpd_register_uri_handler(s_server, &u_favicon);
    httpd_register_uri_handler(s_server, &u_status);
    httpd_register_uri_handler(s_server, &u_display_post);
    httpd_register_uri_handler(s_server, &u_display_opt);
    httpd_register_uri_handler(s_server, &u_wifi_get);
    httpd_register_uri_handler(s_server, &u_wifi_post);
    httpd_register_uri_handler(s_server, &u_wifi_del);
    httpd_register_uri_handler(s_server, &u_wifi_opt);
    httpd_register_uri_handler(s_server, &u_photo_get);
    httpd_register_uri_handler(s_server, &u_photo_opt);
    httpd_register_uri_handler(s_server, &u_photos_get);
    httpd_register_uri_handler(s_server, &u_photos_del);
    httpd_register_uri_handler(s_server, &u_photos_opt);
    httpd_register_uri_handler(s_server, &u_photos_clear);
    httpd_register_uri_handler(s_server, &u_photos_clear_opt);
    httpd_register_uri_handler(s_server, &u_upload);
    httpd_register_uri_handler(s_server, &u_upload_opt);

    ESP_LOGI(TAG, "AP '%s' & HTTP server started (display=%s)",
             (char *)ap_cfg.ap.ssid, s_display_mode);
    return ESP_OK;
}

void net_web_stop(void)
{
    if (s_server)
    {
        httpd_stop(s_server);
        s_server = NULL;
    }
    esp_wifi_stop();
}

bool net_web_is_sta_connected(void)
{
    return s_sta_connected;
}