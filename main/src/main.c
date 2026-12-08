/*
 * Neptune (HH-SLNPT10x / W800) 传感+控制+OTA 节点 v4
 * - 每 10s 上报芯片内部温度（8 次采样平均）
 * - 板载 LED (PB8) 远程开关（on/off/toggle）
 * - WiFi OTA：neptune/cmd/ota 触发，从 HTTP 服务器拉固件升级后自动重启
 *   （payload "update"=默认URL；payload 为 http:// 开头=自定义URL）
 * - HA 自动发现：temperature sensor + switch + button(OTA升级) 三实体
 *
 * 分区表：CONFIG_WM_PARTITION_TABLE_WITH_OTA=y（app + app_ota 双分区）
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <ctype.h>
#include "wmsdk_config.h"
#include "wm_event.h"
#include "wm_wifi.h"
#include "lwipopts.h"
#include "lwip/ip_addr.h"
#include "wm_mqtt_client.h"
#include "wm_drv_adc.h"
#include "wm_drv_gpio.h"
#include "wm_ota_http.h"
#include "wm_ota.h"
#include "wm_error.h"
#include "lcd_probe.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "wm_nm_api.h"

#define LOG_TAG "neptune_node"
#include "wm_log.h"

/* --- topics --- */
#define TEMP_TOPIC       "neptune/sensor/chip_temp/state"
#define TEMP_DISC_TOPIC  "homeassistant/sensor/w800_neptune_temp/config"
#define LED_DISC_TOPIC   "homeassistant/switch/w800_neptune_led/config"
#define LED_CMD_TOPIC    "neptune/cmd/led"
#define LED_STATE_TOPIC  "neptune/switch/led/state"
#define OTA_CMD_TOPIC    "neptune/cmd/ota"
#define OTA_DISC_TOPIC   "homeassistant/button/w800_neptune_ota/config"
#define LCD_CMD_TOPIC    "neptune/cmd/lcd"

/* --- hardware --- */
#define LED_PIN          WM_GPIO_NUM_24   /* PB8：板载 LED */
#define LED_ON_LEVEL     0                /* 低电平点亮（实测正确） */

/* --- OTA --- */
#ifndef APP_OTA_URL_DEFAULT
#define APP_OTA_URL_DEFAULT "http://<LOCAL_IP>:8080/temp_node_ota.img"
#endif
#define OTA_TASK_STACK   6144

/* --- behavior --- */
#define REPORT_PERIOD_MS 10000
#define TEMP_SAMPLES     8
#define SAMPLE_GAP_MS    150
#define SENSOR_TASK_STACK 4096
#define SENSOR_TASK_PRIO  5

#define DEV_IDENTIFIERS  "\"identifiers\":[\"w800_neptune\"],\"name\":\"Neptune W800\"," \
                         "\"model\":\"HH-SLNPT10x\",\"manufacturer\":\"HOPERUN/WinnerMicro\""

static wm_mqtt_client_handle_t g_client = NULL;
static volatile int  g_led_cmd = -1;     /* -1 无 / 0 off / 1 on / 2 toggle */
static volatile bool g_led_on = false;
static volatile bool g_ota_go = false;
static volatile int  g_lcd_cmd = -1;     /* -1 无 / 0=off 8=on 4-7=方向 */
static volatile bool g_wt_mode = false;  /* wiretest 探针模式 */
static wm_device_t  *g_adc_dev = NULL;   /* ADC 读电压用（MQTT 命令跨任务访问） */
static float g_last_temp = 0.0f;
static char g_ota_url[160] = APP_OTA_URL_DEFAULT;

/* ---------- GPIO ---------- */
static void led_write(bool on)
{
    g_led_on = on;
    if (on == (LED_ON_LEVEL == 0))
        wm_drv_gpio_data_reset(LED_PIN);
    else
        wm_drv_gpio_data_set(LED_PIN);
    wm_log_info("LED %s", on ? "ON" : "OFF");
}

static void led_init(void)
{
    wm_drv_gpio_init("gpio");
    wm_drv_gpio_iomux_func_sel(LED_PIN, WM_GPIO_IOMUX_FUN5);
    wm_drv_gpio_set_dir(LED_PIN, WM_GPIO_DIR_OUTPUT);
    led_write(false);
}

/* ---------- MQTT publish helpers ---------- */
static int publish_str(const char *topic, const char *payload, int retain)
{
    return wm_mqtt_client_publish(g_client, topic, payload, 0, 0, retain);
}

static void publish_discovery(void)
{
    char cfg[512];

    snprintf(cfg, sizeof(cfg),
        "{\"name\":\"Neptune chip temp\",\"unique_id\":\"w800_neptune_chip_temp\","
        "\"state_topic\":\"" TEMP_TOPIC "\",\"device_class\":\"temperature\","
        "\"unit_of_measurement\":\"\\u00b0C\",\"value_template\":\"{{ value_json.temp_c }}\","
        "\"device\":{" DEV_IDENTIFIERS "}}");
    wm_log_info("temp discovery rc=%d", publish_str(TEMP_DISC_TOPIC, cfg, 1));

    snprintf(cfg, sizeof(cfg),
        "{\"name\":\"Neptune LED\",\"unique_id\":\"w800_neptune_led\","
        "\"command_topic\":\"" LED_CMD_TOPIC "\",\"state_topic\":\"" LED_STATE_TOPIC "\","
        "\"payload_on\":\"on\",\"payload_off\":\"off\","
        "\"state_on\":\"ON\",\"state_off\":\"OFF\",\"icon\":\"mdi:led-on\","
        "\"device\":{" DEV_IDENTIFIERS "}}");
    wm_log_info("led discovery rc=%d", publish_str(LED_DISC_TOPIC, cfg, 1));

    snprintf(cfg, sizeof(cfg),
        "{\"name\":\"Neptune OTA update\",\"unique_id\":\"w800_neptune_ota\","
        "\"command_topic\":\"" OTA_CMD_TOPIC "\",\"payload_press\":\"update\","
        "\"icon\":\"mdi:cloud-upload\",\"device_class\":\"update\","
        "\"device\":{" DEV_IDENTIFIERS "}}");
    wm_log_info("ota discovery rc=%d", publish_str(OTA_DISC_TOPIC, cfg, 1));

    publish_str(LED_STATE_TOPIC, g_led_on ? "ON" : "OFF", 1);
}

/* ---------- OTA ---------- */
static void wm_ota_state_callback(wm_ota_state_t *ota_state)
{
    wm_log_info("OTA status=%d progress=%d%%", ota_state->status, ota_state->progress);
    if (ota_state->status == WM_OTA_STATUS_UPGRADE_START)
        wm_log_info("OTA finished, rebooting...");
}

static void ota_task(void *arg)
{
    wm_ota_http_cfg_t cfg = {
        .fw_url = g_ota_url, .ota_get_file_cb = NULL,
        .ota_state_cb = wm_ota_state_callback, .reboot = true
    };
    wm_log_info("OTA start: %s", g_ota_url);
    int ret = wm_ota_http_update(&cfg);
    if (ret != WM_ERR_SUCCESS) {
        wm_log_error("OTA http update error: %d (retry by pressing button again)", ret);
    }
    vTaskDelete(NULL);
}

/* ---------- MQTT events ---------- */
static void event_handler_mqtt_connected(wm_mqtt_event_data_t *data, void *priv)
{
    wm_log_info("mqtt connected");
    wm_mqtt_client_subscribe(priv, LED_CMD_TOPIC, 0);
    wm_mqtt_client_subscribe(priv, OTA_CMD_TOPIC, 0);
    wm_mqtt_client_subscribe(priv, LCD_CMD_TOPIC, 0);
}

static void event_handler_mqtt_recved_data(wm_mqtt_event_data_t *data, void *priv)
{
    int tlen = data->mqtt_client_data_info.topic_len;
    const char *tp = data->mqtt_client_data_info.topic;

    if (tlen == (int)strlen(LED_CMD_TOPIC) && memcmp(tp, LED_CMD_TOPIC, tlen) == 0) {
        char p[16] = {0};
        int n = data->mqtt_client_data_info.payload_len < 15 ? data->mqtt_client_data_info.payload_len : 15;
        memcpy(p, data->mqtt_client_data_info.payload, n);
        for (char *c = p; *c; c++) *c = (char)tolower((unsigned char)*c);
        if      (!strcmp(p, "on"))     g_led_cmd = 1;
        else if (!strcmp(p, "off"))    g_led_cmd = 0;
        else if (!strcmp(p, "toggle")) g_led_cmd = 2;
        else wm_log_warn("unknown led cmd: %s", p);
    } else if (tlen == (int)strlen(OTA_CMD_TOPIC) && memcmp(tp, OTA_CMD_TOPIC, tlen) == 0) {
        int plen = data->mqtt_client_data_info.payload_len;
        if (plen > 7 && strncasecmp(data->mqtt_client_data_info.payload, "http://", 7) == 0) {
            int n = plen < (int)sizeof(g_ota_url) - 1 ? plen : (int)sizeof(g_ota_url) - 1;
            memcpy((char *)g_ota_url, data->mqtt_client_data_info.payload, n);
            ((char *)g_ota_url)[n] = '\0';
        } /* 否则沿用当前/默认 URL */
        g_ota_go = true;
    } else if (tlen == (int)strlen(LCD_CMD_TOPIC) && memcmp(tp, LCD_CMD_TOPIC, tlen) == 0) {
        char p[16] = {0};
        int n = data->mqtt_client_data_info.payload_len < 15 ? data->mqtt_client_data_info.payload_len : 15;
        memcpy(p, data->mqtt_client_data_info.payload, n);
        for (char *c = p; *c; c++) *c = (char)tolower((unsigned char)*c);
        if      (!strcmp(p, "off"))  g_lcd_cmd = LCD_IC_OFF;
        else if (!strcmp(p, "on"))   g_lcd_cmd = 8;   /* 重初始化并回状态页 */
        else if (!strcmp(p, "dir0")) g_lcd_cmd = 4;
        else if (!strcmp(p, "dir1")) g_lcd_cmd = 5;
        else if (!strcmp(p, "dir2")) g_lcd_cmd = 6;
        else if (!strcmp(p, "dir3")) g_lcd_cmd = 7;
        else if (!strcmp(p, "probe")) g_lcd_cmd = 9;
        else if (!strcmp(p, "allon"))  g_lcd_cmd = 10;
        else if (!strcmp(p, "alloff")) g_lcd_cmd = 11;
        else if (!strcmp(p, "fullon"))  g_lcd_cmd = 12;  /* 0xA5 全亮 */
        else if (!strcmp(p, "readback")) g_lcd_cmd = 13; /* GPIO 回读 */
        else if (!strcmp(p, "wiretest")) g_lcd_cmd = 14; /* 探针模式 */
        else if (!strncmp(p, "outtest", 7) && p[7] >= '0' && p[7] <= '9') {
            int gp = atoi(p + 7);            /* outtest26 = GPIO26 输出0 */
            if (gp >= 0 && gp <= 31) g_lcd_cmd = 100 + gp;
        }
        else if (!strcmp(p, "regdump")) {
            oled_regdump();                  /* 寄存器全 dump（排查死针） */
        }
        else if (!strncmp(p, "adc", 3)) { /* 读 ADC 电压：adc=全部（有串扰），adc0-3=单通道 */
            int mv = -1;
            int only = -1;   /* -1=全读，0-3=单通道 */
            if (p[3] >= '0' && p[3] <= '3') only = p[3] - '0';
            if (g_wt_mode) { oled_wiretest_stop(); g_wt_mode = false; led_init(); led_write(g_led_on); }
            const wm_adc_channel_t chs[4] = {WM_ADC_CHANNEL_0, WM_ADC_CHANNEL_1,
                                             WM_ADC_CHANNEL_2, WM_ADC_CHANNEL_3};
            const char *names[4] = {"CH0/PA1", "CH1/PA4", "CH2/PA3", "CH3/PA2"};
            if (g_adc_dev) {
                int vdd = -1;
                if (wm_drv_adc_chip_voltage_read_vdd(g_adc_dev, &vdd) == WM_ERR_SUCCESS)
                    wm_log_info("ADC VDD(内部基准): %d mV", vdd);
                for (int i = 0; i < 4; i++) {
                    if (only >= 0 && i != only) continue;
                    if (wm_drv_adc_oneshot(g_adc_dev, chs[i], &mv) == WM_ERR_SUCCESS)
                        wm_log_info("ADC %s: %d mV", names[i], mv);
                    vTaskDelay(pdMS_TO_TICKS(30));   /* 通道切换稳定间隔 */
                }
            } else {
                wm_log_error("adc dev null");
            }
        }
        else wm_log_warn("unknown lcd cmd: %s", p);
    }
    free(data->mqtt_client_data_info.topic);
    free(data->mqtt_client_data_info.payload);
}

static void event_handler_mqtt_event(wm_event_group_t group, int event, wm_mqtt_event_data_t *data, void *priv)
{
    switch (event) {
        case WM_EVENT_MQTT_CLIENT_CONNECTED:
            event_handler_mqtt_connected(data, priv);
            break;
        case WM_EVENT_MQTT_CLIENT_DISCONNECTED:
            wm_log_info("mqtt disconnected");
            break;
        case WM_EVENT_MQTT_CLIENT_DATA:
            event_handler_mqtt_recved_data(data, priv);
            break;
        default:
            break;
    }
}

/* ---------- WiFi ---------- */
static void wifi_init_sta(void)
{
    wm_nm_wifi_station_cfg_t cfg = { CONFIG_EXAMPLE_WIFI_SSID, CONFIG_EXAMPLE_WIFI_PASSWORD };
    int ret                      = wm_nm_start_wifi_station(&cfg);
    if (ret != WM_ERR_SUCCESS) {
        wm_log_error("wifi station start fail: %d", ret);
        return;
    }
    while (wm_nm_get_wifi_station_state() != WM_NM_WIFI_STA_GOT_IP) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    wm_log_info("wifi station start success, network is ready!");
}

/* ---------- main task ---------- */
static void sensor_task(void *arg)
{
    wm_device_t *adc_dev = wm_drv_adc_init("adc");
    char payload[64];
    bool discovery_ok = false;
    g_adc_dev = adc_dev;

    led_init();

    if (adc_dev == NULL) {
        wm_log_error("adc init failed");
        vTaskDelete(NULL);
        return;
    }

    while (g_client == NULL)
        vTaskDelay(pdMS_TO_TICKS(1000));

    while (1) {
        if (!discovery_ok && g_client != NULL) {
            publish_discovery();
            discovery_ok = true;
        }

        /* OTA 命令 → 独立任务执行（阻塞下载，完成后自动重启） */
        if (g_ota_go) {
            g_ota_go = false;
            if (xTaskCreate(ota_task, "ota", OTA_TASK_STACK, NULL,
                            configMAX_PRIORITIES - 10, NULL) != pdTRUE)
                wm_log_error("ota task create failed");
        }

        /* 温度：8 次采样取平均 */
        long long sum = 0;
        int ok = 0;
        for (int i = 0; i < TEMP_SAMPLES; i++) {
            int t = 0;
            if (wm_drv_thermal_sensor_read_temperature(adc_dev, &t) == WM_ERR_SUCCESS) {
                sum += t;
                ok++;
            }
            vTaskDelay(pdMS_TO_TICKS(SAMPLE_GAP_MS));
        }
        if (ok > 0) {
            long long avg = sum / ok;
            snprintf(payload, sizeof(payload), "{\"temp_c\":%lld.%03lld}",
                     avg / 1000, avg % 1000);
            wm_log_info("publish %s (%d samples)", payload, ok);
            publish_str(TEMP_TOPIC, payload, 0);
            g_last_temp = (float)avg / 1000.0f;
            if (!g_wt_mode && (g_lcd_cmd == -1 || g_lcd_cmd == 8))
                oled_show_status(g_last_temp, g_led_on);   /* OLED 状态页随温度刷新 */
        } else {
            wm_log_error("read temperature failed");
        }

        /* 剩余周期：每 100ms 查命令 */
        for (int w = 0; w < (REPORT_PERIOD_MS - TEMP_SAMPLES * SAMPLE_GAP_MS) / 100; w++) {
            vTaskDelay(pdMS_TO_TICKS(100));
            if (g_lcd_cmd >= 0) {
                if (g_lcd_cmd == 14) {
                    oled_wiretest_start();
                    g_wt_mode = true;
                    g_lcd_cmd = -1;
                } else if (g_lcd_cmd >= 100) {
                    oled_outtest_start(g_lcd_cmd - 100);   /* 100+GPIO：指定针输出0 */
                    g_wt_mode = true;
                    g_lcd_cmd = -1;
                } else {
                    if (g_wt_mode) { oled_wiretest_stop(); g_wt_mode = false; led_init(); led_write(g_led_on); }
                    wm_log_info("LCD probe: %d", g_lcd_cmd);
                    lcd_probe_show(g_lcd_cmd);   /* bit-bang 填充约 1~2 秒 */
                    g_lcd_cmd = -1;
                }
            }
            if (g_wt_mode) {
                char wtbuf[48];
                if (oled_wiretest_poll(wtbuf, sizeof(wtbuf)))
                    publish_str("neptune/debug/wiretest", wtbuf, 0);
            }
            if (g_led_cmd >= 0) {
                if (g_led_cmd == 1)      led_write(true);
                else if (g_led_cmd == 0) led_write(false);
                else                     led_write(!g_led_on);
                publish_str(LED_STATE_TOPIC, g_led_on ? "ON" : "OFF", 1);
                if (!g_wt_mode) oled_show_status(g_last_temp, g_led_on);   /* LED 状态同步到屏 */
                g_led_cmd = -1;
            }
        }
    }
}

int main(void)
{
    wifi_init_sta();

    wm_mqtt_client_config_t mqtt_cfg = {
        .uri = CONFIG_BROKER_URL,
    };
    g_client = wm_mqtt_client_init(&mqtt_cfg);
    if (g_client) {
        wm_event_add_callback(WM_MQTT_EV, WM_EVENT_ANY_TYPE, (wm_event_callback)event_handler_mqtt_event, g_client);
        wm_mqtt_client_connect(g_client);
    } else {
        wm_log_error("mqtt client init failed");
    }

    xTaskCreate(sensor_task, "sensor", SENSOR_TASK_STACK, NULL, SENSOR_TASK_PRIO, NULL);

    return 0;
}
