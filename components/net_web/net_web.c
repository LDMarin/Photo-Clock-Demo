#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "bsp_c5_lcd.h"
#include "media_store.h"
#include "net_web.h"

static const char *TAG = "net_web";

static net_web_config_t s_cfg;
static httpd_handle_t s_server = NULL;
static EventGroupHandle_t s_wifi_events = NULL;
static bool s_sta_connected = false;
static uint32_t s_interval_ms = 8000;
static bool s_shuffle = false;

#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT BIT1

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

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START)
    {
        esp_wifi_connect();
    }
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED)
    {
        s_sta_connected = false;
        if (s_wifi_events)
            xEventGroupSetBits(s_wifi_events, WIFI_FAIL_BIT);
    }
    else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP)
    {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        s_sta_connected = true;
        ESP_LOGI(TAG, "STA IP: " IPSTR, IP2STR(&ev->ip_info.ip));
        if (s_wifi_events)
            xEventGroupSetBits(s_wifi_events, WIFI_CONNECTED_BIT);
    }
}

static esp_err_t root_get_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, INDEX_HTML, strlen(INDEX_HTML));
}

static esp_err_t status_get_handler(httpd_req_t *req)
{
    char buf[256];
    size_t free_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t max_blk = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    int n = snprintf(buf, sizeof(buf),
                     "{\"sta\":%s,\"interval_ms\":%u,\"shuffle\":%s,\"heap_free\":%u,\"heap_max_block\":%u}",
                     s_sta_connected ? "true" : "false",
                     (unsigned)s_interval_ms,
                     s_shuffle ? "true" : "false",
                     (unsigned)free_int,
                     (unsigned)max_blk);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, buf, n);
}

static esp_err_t upload_post_handler(httpd_req_t *req)
{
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

    media_image_info_t info = {0};
    esp_err_t perr = media_store_probe_jpeg(tmp_path, &info);
    if (perr != ESP_OK || info.width != BSP_LCD_H_RES || info.height != BSP_LCD_V_RES)
    {
        unlink(tmp_path);
        bsp_spi_unlock();
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Must be 172x320 baseline JPEG");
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
    ESP_ERROR_CHECK(esp_wifi_start());

    httpd_config_t hcfg = HTTPD_DEFAULT_CONFIG();
    hcfg.stack_size = 6144;
    hcfg.max_uri_handlers = 6;
    ESP_ERROR_CHECK(httpd_start(&s_server, &hcfg));

    httpd_uri_t u_root = {.uri = "/", .method = HTTP_GET, .handler = root_get_handler};
    httpd_uri_t u_status = {.uri = "/api/status", .method = HTTP_GET, .handler = status_get_handler};
    httpd_uri_t u_upload = {.uri = "/api/upload", .method = HTTP_POST, .handler = upload_post_handler};
    httpd_register_uri_handler(s_server, &u_root);
    httpd_register_uri_handler(s_server, &u_status);
    httpd_register_uri_handler(s_server, &u_upload);

    ESP_LOGI(TAG, "AP '%s' & HTTP server started", (char *)ap_cfg.ap.ssid);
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