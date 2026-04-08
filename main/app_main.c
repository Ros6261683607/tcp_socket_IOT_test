#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "lwip/sockets.h"
#include "driver/gpio.h"
#include "soc/soc.h"
#include "soc/rtc_cntl_reg.h"

#define WIFI_SSID      "sidd"
#define WIFI_PASS      "12345678"
#define WIFI_MAX_RETRY 5
#define TCP_PORT       3333
#define LED_PIN        GPIO_NUM_2

static const char *TAG = "TCP_SERVER";
static EventGroupHandle_t wifi_event_group;
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1
static int  wifi_retry = 0;
static bool led_state  = false;

static void wifi_event_handler(void* arg, esp_event_base_t base,
                                int32_t event_id, void* event_data)
{
    if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START)
        esp_wifi_connect();
    else if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        if (wifi_retry < WIFI_MAX_RETRY) { esp_wifi_connect(); wifi_retry++; }
        else xEventGroupSetBits(wifi_event_group, WIFI_FAIL_BIT);
    } else if (base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t* e = (ip_event_got_ip_t*)event_data;
        ESP_LOGI(TAG, "IP: " IPSTR, IP2STR(&e->ip_info.ip));
        ESP_LOGI(TAG, "TCP Terminal app -> connect to " IPSTR ":%d",
                 IP2STR(&e->ip_info.ip), TCP_PORT);
        wifi_retry = 0;
        xEventGroupSetBits(wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

static void wifi_init(void)
{
    wifi_event_group = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL));
    wifi_config_t wifi_config = {
        .sta = { .ssid = WIFI_SSID, .password = WIFI_PASS,
                 .threshold.authmode = WIFI_AUTH_WPA2_PSK },
    };
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
    EventBits_t bits = xEventGroupWaitBits(wifi_event_group,
        WIFI_CONNECTED_BIT | WIFI_FAIL_BIT, pdFALSE, pdFALSE, portMAX_DELAY);
    if (bits & WIFI_FAIL_BIT) { ESP_LOGE(TAG, "WiFi failed!"); esp_restart(); }
}

static void tcp_server_task(void* pvParameters)
{
    char rx_buf[64];
    int listen_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    int opt = 1;
    setsockopt(listen_sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in dest_addr = {
        .sin_addr.s_addr = htonl(INADDR_ANY),
        .sin_family      = AF_INET,
        .sin_port        = htons(TCP_PORT),
    };
    bind(listen_sock, (struct sockaddr*)&dest_addr, sizeof(dest_addr));
    listen(listen_sock, 1);

    ESP_LOGI(TAG, "TCP Server ready on port %d", TCP_PORT);

    while (1)
    {
        struct sockaddr_in src;
        socklen_t len = sizeof(src);
        int sock = accept(listen_sock, (struct sockaddr*)&src, &len);
        ESP_LOGI(TAG, "Client connected!");

        const char* welcome =
            "ESP32 TCP Server\r\nCommands: LED_ON | LED_OFF | STATUS\r\n";
        send(sock, welcome, strlen(welcome), 0);

        while (1)
        {
            memset(rx_buf, 0, sizeof(rx_buf));
            int n = recv(sock, rx_buf, sizeof(rx_buf) - 1, 0);
            if (n <= 0) break;

            /* Remove \r \n */
            char cmd[32] = {0};
            int  ci = 0;
            for (int i = 0; i < n && ci < 31; i++)
                if (rx_buf[i] != '\r' && rx_buf[i] != '\n')
                    cmd[ci++] = rx_buf[i];

            ESP_LOGI(TAG, "Cmd: [%s]", cmd);
            char resp[32] = {0};

            if (strcmp(cmd, "LED_ON") == 0) {
                led_state = true;
                gpio_set_level(LED_PIN, 1);
                snprintf(resp, sizeof(resp), "ACK:LED_ON\r\n");
            } else if (strcmp(cmd, "LED_OFF") == 0) {
                led_state = false;
                gpio_set_level(LED_PIN, 0);
                snprintf(resp, sizeof(resp), "ACK:LED_OFF\r\n");
            } else if (strcmp(cmd, "STATUS") == 0) {
                snprintf(resp, sizeof(resp), "STATUS:LED=%s\r\n",
                         led_state ? "ON" : "OFF");
            } else {
                snprintf(resp, sizeof(resp), "ERR:UNKNOWN\r\n");
            }

            send(sock, resp, strlen(resp), 0);
            ESP_LOGI(TAG, "Resp: %s", resp);
        }

        close(sock);
        ESP_LOGI(TAG, "Client disconnected. Waiting...");
    }
}

void app_main(void)
{
    WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0);

    printf("\n========================================\n");
    printf("  TCP Server — Altrobyte\n");
    printf("  Test with: TCP Terminal app\n");
    printf("========================================\n\n");

    gpio_reset_pin(LED_PIN);
    gpio_set_direction(LED_PIN, GPIO_MODE_OUTPUT);
    gpio_set_level(LED_PIN, 0);

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES ||
        ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
    wifi_init();
    xTaskCreate(tcp_server_task, "tcp_server", 4096, NULL, 5, NULL);
}