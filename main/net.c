#include "net.h"

#include <string.h>

#include "cmd.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "mdns.h"
#include "nvs.h"
#include "sdkconfig.h"

#define CLIENTS_MAX 3

static const char *TAG = "net";
static esp_netif_t *netif;
static char ip_str[20];
static volatile int clients;

static void load_creds(char *ssid, size_t sl, char *pass, size_t pl)
{
    nvs_handle_t h;
    strlcpy(ssid, CONFIG_RC_WIFI_SSID, sl);
    strlcpy(pass, CONFIG_RC_WIFI_PASSWORD, pl);
    if (nvs_open("net", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_str(h, "ssid", ssid, &sl);
        nvs_get_str(h, "pass", pass, &pl);
        nvs_close(h);
    }
}

static void connect_sta(void)
{
    wifi_config_t wc = { 0 };
    load_creds((char *)wc.sta.ssid, sizeof wc.sta.ssid,
               (char *)wc.sta.password, sizeof wc.sta.password);
    if (!wc.sta.ssid[0]) {
        ESP_LOGW(TAG, "no Wi-Fi network set: `wifi SSID PASS` on the console");
        return;
    }
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    esp_wifi_connect();
    ESP_LOGI(TAG, "joining %s", wc.sta.ssid);
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        connect_sta();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *e = data;
        ESP_LOGW(TAG, "disconnected, reason %d%s", e->reason,
                 e->reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
                 e->reason == WIFI_REASON_AUTH_FAIL ? " (wrong password?)"
                 : e->reason == WIFI_REASON_NO_AP_FOUND ? " (network not found)" : "");
        ip_str[0] = 0;
        vTaskDelay(pdMS_TO_TICKS(2000));
        connect_sta();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        snprintf(ip_str, sizeof ip_str, IPSTR, IP2STR(&e->ip_info.ip));
        ESP_LOGI(TAG, "%s (%s.local) port %d", ip_str, CONFIG_RC_HOSTNAME,
                 CONFIG_RC_TCP_PORT);
    }
}

bool net_set_wifi(const char *ssid, const char *pass)
{
    nvs_handle_t h;
    if (nvs_open("net", NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    bool ok = nvs_set_str(h, "ssid", ssid) == ESP_OK &&
              nvs_set_str(h, "pass", pass) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    if (ok) {
        if (ip_str[0]) {
            esp_wifi_disconnect();  /* the disconnect event reconnects */
        } else {
            connect_sta();          /* not connected: no event will come */
        }
    }
    return ok;
}

void net_ip(char *buf, size_t len)
{
    strlcpy(buf, ip_str, len);
}

void net_status(char *buf, size_t len)
{
    char ssid[33], pass[65];
    if (ip_str[0]) {
        strlcpy(buf, ip_str, len);
        return;
    }
    load_creds(ssid, sizeof ssid, pass, sizeof pass);
    strlcpy(buf, ssid[0] ? "Wi-Fi: joining" : "Wi-Fi: not set", len);
}

/* ------------------------------------------------------------ TCP server */

static void sock_write(void *ctx, const char *s, size_t n)
{
    int fd = (int)(intptr_t)ctx;
    while (n) {
        int w = send(fd, s, n, 0);
        if (w <= 0) {
            return;
        }
        s += w;
        n -= w;
    }
}

static void client_task(void *arg)
{
    int fd = (int)(intptr_t)arg;
    struct session s = {
        .o = { sock_write, (void *)(intptr_t)fd },
    };
    char line[200];
    size_t n = 0;
    bool open = true;

    outf(&s.o, "FT7900 radio controller; auth PASSWORD, then help");
    while (open) {
        fd_set rf;
        struct timeval tv = { 0, 50000 };
        FD_ZERO(&rf);
        FD_SET(fd, &rf);
        int r = select(fd + 1, &rf, NULL, NULL, &tv);
        if (r < 0) {
            break;
        }
        if (r > 0) {
            char buf[64];
            int got = recv(fd, buf, sizeof buf, 0);
            if (got <= 0) {
                break;
            }
            for (int i = 0; i < got && open; i++) {
                if (buf[i] == '\n' || buf[i] == '\r') {
                    line[n] = 0;
                    if (n) {
                        open = cmd_exec(&s, line);
                    }
                    n = 0;
                } else if (n + 1 < sizeof line) {
                    line[n++] = buf[i];
                }
            }
        }
        cmd_poll(&s);
    }
    close(fd);
    clients--;
    vTaskDelete(NULL);
}

static void server_task(void *arg)
{
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(CONFIG_RC_TCP_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    int ls = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    int yes = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    if (bind(ls, (struct sockaddr *)&addr, sizeof addr) || listen(ls, 2)) {
        ESP_LOGE(TAG, "cannot listen on %d", CONFIG_RC_TCP_PORT);
        vTaskDelete(NULL);
    }
    for (;;) {
        int fd = accept(ls, NULL, NULL);
        if (fd < 0) {
            continue;
        }
        if (clients >= CLIENTS_MAX) {
            const char *m = "error: too many clients\r\n";
            send(fd, m, strlen(m), 0);
            close(fd);
            continue;
        }
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof yes);
        clients++;
        if (xTaskCreate(client_task, "client", 6144, (void *)(intptr_t)fd, 5,
                        NULL) != pdPASS) {
            close(fd);
            clients--;
        }
    }
}

void net_start(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    netif = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(netif, CONFIG_RC_HOSTNAME);
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_NONE);          /* steady latency */

    if (mdns_init() == ESP_OK) {
        mdns_hostname_set(CONFIG_RC_HOSTNAME);
        mdns_service_add(NULL, "_ft7900", "_tcp", CONFIG_RC_TCP_PORT, NULL, 0);
    }
    xTaskCreate(server_task, "server", 4096, NULL, 5, NULL);
}
