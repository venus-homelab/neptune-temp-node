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
#include "wm_cli.h"
#include "wm_ft_param.h"
#include "wm_drv_flash.h"

/* v25-rMAC（2026-12-13）：ft 区已被历次烧录覆盖（wm_ft_get_mac_addr 返回
 * ff:ff:ff:ff:ff:ff，广播 MAC 连 AP 会把全家 WiFi 打崩）。强符号覆盖 SDK
 * wm_system.a 的 weak 实现，用 locally-administered 缺省 MAC。 */
int wm_sys_get_mac_addr(wm_mac_type_t mac_type, uint8_t *mac_addr, uint8_t mac_addr_len)
{
    static const unsigned char fb[6] = {0x02, 0x42, 0x57, 0x38, 0x30, 0x30};
    int k;
    if (mac_addr == 0 || mac_addr_len != 6) return -3;
    for (k = 0; k < 6; k++) mac_addr[k] = fb[k];
    return 0;
}

/* startup.S（SDK xt804）遗留的 12-09 启动打点调用——v25 构建无 boot_trace.o，
 * 提供空实现满足链接（打点由 RTT 侧 board.c 承担）。 */
void bt_mark(char c) { (void)c; }
void bt_hex(unsigned int v) { (void)v; }
/* trap_c.c（SDK xt804）12-09 异常 dump 遗留引用——v25（FreeRTOS）无 RTT
 * 切换三态，提供空定义满足链接。 */
volatile unsigned int rt_interrupt_from_thread = 0;
volatile unsigned int rt_interrupt_to_thread = 0;
volatile unsigned int rt_thread_switch_interrupt_flag = 0;
volatile unsigned int bt_f_tspend = 0;
volatile unsigned int bt_f_switch = 0;
void bt_dump_flags(void) { }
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

#define FW_VERSION       "v26-cli-ftfix"

#define DEV_IDENTIFIERS  "\"identifiers\":[\"w800_neptune\"],\"name\":\"Neptune W800\"," \
                         "\"model\":\"HH-SLNPT10x\",\"manufacturer\":\"HOPERUN/WinnerMicro\""

static wm_mqtt_client_handle_t g_client = NULL;
static volatile int  g_led_cmd = -1;     /* -1 无 / 0 off / 1 on / 2 toggle */
static volatile bool g_led_on = false;
static volatile bool g_ota_go = false;
static volatile int  g_lcd_cmd = -1;     /* -1 无 / 0=off 8=on 4-7=方向 */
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

/* 开机 LED 闪 3 下（自检信号，结束保持熄灭） */
static void boot_blink(void)
{
    for (int i = 0; i < 3; i++) {
        wm_drv_gpio_data_reset(LED_PIN);            /* 低电平点亮 */
        vTaskDelay(pdMS_TO_TICKS(120));
        wm_drv_gpio_data_set(LED_PIN);
        vTaskDelay(pdMS_TO_TICKS(120));
    }
}

/* ---------- ft 分区自修复 ----------
 * ft(0x0/0x1000) 存出厂 RF 校准/MAC；被擦成全 FF 后 rf_cal_flag 无效，
 * RF 驱动拒绝初始化 → WiFi 永远起不来。检测到魔数缺失时用 SDK 官方
 * wm_ft_set_* API 写入中性参数（DC/IQ/gain 保持全 FF = 不补偿，与
 * v25-rMAC 之前"ft 被覆盖但能连"时的实际生效值一致），并置校准标志。 */
#define FT_MAGIC 0xA0FFFF9FUL

static bool ft_valid(void)
{
    wm_device_t *flash_dev = wm_dt_get_device_by_name("iflash");
    uint32_t magic = 0;
    if (!flash_dev ||
        wm_drv_flash_read(flash_dev, 0, (uint8_t *)&magic, 4) != WM_ERR_SUCCESS)
        return false;
    return magic == FT_MAGIC;
}

static void ft_repair(void)
{
    uint8_t  mac[6]    = { 0x02, 0x42, 0x57, 0x38, 0x30, 0x30 };
    uint8_t  btmac[6]  = { 0x02, 0x42, 0x57, 0x38, 0x30, 0x31 };
    int32_t  freq0     = 0;
    uint32_t cal_done  = 1;
    wm_ft_adc_cal_t adc_cal = { 0 };   /* valid_cnt=0：不用 ADC 通道校准 */

    wm_log_warn("ft partition invalid, writing neutral params...");
    int r1 = wm_ft_set_mac_addr(mac);
    int r2 = wm_ft_set_bt_mac_addr(btmac);
    int r3 = wm_ft_freq_err_op((uint8_t *)&freq0, 1);
    int r4 = wm_ft_rf_cal_finish_op((uint8_t *)&cal_done, 1);
    int r5 = wm_ft_set_adc_cal_param(&adc_cal);
    wm_log_warn("ft repair: mac=%d bt=%d freq=%d calflag=%d adc=%d",
                r1, r2, r3, r4, r5);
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
            if (g_lcd_cmd == -1 || g_lcd_cmd == 8)
                oled_show_status(g_last_temp, g_led_on);   /* OLED 状态页随温度刷新 */
        } else {
            wm_log_error("read temperature failed");
        }

        /* 剩余周期：每 100ms 查命令 */
        for (int w = 0; w < (REPORT_PERIOD_MS - TEMP_SAMPLES * SAMPLE_GAP_MS) / 100; w++) {
            vTaskDelay(pdMS_TO_TICKS(100));
            if (g_lcd_cmd >= 0) {
                wm_log_info("LCD probe: %d", g_lcd_cmd);
                lcd_probe_show(g_lcd_cmd);   /* bit-bang 填充约 1~2 秒 */
                g_lcd_cmd = -1;
            }
            if (g_led_cmd >= 0) {
                if (g_led_cmd == 1)      led_write(true);
                else if (g_led_cmd == 0) led_write(false);
                else                     led_write(!g_led_on);
                publish_str(LED_STATE_TOPIC, g_led_on ? "ON" : "OFF", 1);
                oled_show_status(g_last_temp, g_led_on);   /* LED 状态同步到屏 */
                g_led_cmd = -1;
            }
        }
    }
}

/* ---------- 串口 CLI 命令 ---------- */
#include "wm_hal_flash.h"

static wm_flash_reg_t *fl_hw(void)
{
    wm_device_t *dev = wm_dt_get_device_by_name("iflash");
    if (!dev || !dev->hw) return NULL;
    return (wm_flash_reg_t *)((wm_dt_hw_iflash_t *)dev->hw)->reg_base;
}

static uint8_t fl_read_sr_cmd(wm_flash_reg_t *hw, uint8_t cmd)
{
    wm_ll_flash_reset_cmd_info(hw, 0);
    wm_ll_flash_set_cmd_info_cmd(hw, cmd);
    wm_ll_flash_set_cmd_info_is_read_cmd(hw, 1);
    wm_ll_flash_set_cmd_info_has_data(hw, 1);
    wm_ll_flash_set_cmd_info_data_size(hw, 0);
    wm_ll_flash_set_cmd_start_start(hw, 1);
    while (wm_ll_flash_get_cmd_start_start(hw)) ;
    return (uint8_t)(wm_ll_flash_read_data_from_fifo(0) & 0xFF);
}

static void fl_write_sr_cmd(wm_flash_reg_t *hw, uint8_t cmd_wrsr, uint8_t val)
{
    wm_ll_flash_reset_cmd_info(hw, 0);
    wm_ll_flash_set_cmd_info_cmd(hw, 0x06);          /* WREN */
    wm_ll_flash_set_cmd_start_start(hw, 1);
    while (wm_ll_flash_get_cmd_start_start(hw)) ;

    wm_ll_flash_reset_cmd_info(hw, 0);
    wm_ll_flash_set_cmd_info_cmd(hw, cmd_wrsr);      /* WRSR/WRSR1 */
    wm_ll_flash_set_cmd_info_is_pp(hw, 1);
    wm_ll_flash_set_cmd_info_has_data(hw, 1);
    wm_ll_flash_set_cmd_info_data_size(hw, 0);
    wm_ll_flash_write_data_to_fifo(0, val);
    wm_ll_flash_set_cmd_start_start(hw, 1);
    while (wm_ll_flash_get_cmd_start_start(hw)) ;
}

static void cli_cmd_flsr(int argc, char *argv[])
{
    (void)argc; (void)argv;
    wm_flash_reg_t *hw = fl_hw();
    if (!hw) { wm_cli_printf("no iflash dev\r\n"); return; }
    uint8_t sr  = fl_read_sr_cmd(hw, 0x05);
    uint8_t sr1 = fl_read_sr_cmd(hw, 0x35);
    wm_cli_printf("SR  (0x05) = %02x  [BP2 BP1 BP0 TB SECReserved WEL BUSY]\r\n", sr);
    wm_cli_printf("SR1 (0x35) = %02x\r\n", sr1);
}

static void cli_cmd_flwr(int argc, char *argv[])
{
    wm_flash_reg_t *hw = fl_hw();
    if (!hw) { wm_cli_printf("no iflash dev\r\n"); return; }
    if (argc < 2) { wm_cli_printf("usage: flwr <0xNN>   (write SR, e.g. flwr 0x00)\r\n"); return; }
    uint8_t val = (uint8_t)strtoul(argv[1], NULL, 0);
    fl_write_sr_cmd(hw, 0x01, val);
    uint8_t sr = fl_read_sr_cmd(hw, 0x05);
    wm_cli_printf("SR now = %02x (want %02x)\r\n", sr, val);
}

WM_CLI_CMD_DEFINE(flsr, cli_cmd_flsr, read flash status registers, flsr);
WM_CLI_CMD_DEFINE(flwr, cli_cmd_flwr, write flash status register SR, flwr <val>);
extern int wm_drv_iflash_wr_with_erase_private(wm_device_t *dev, uint32_t offset, uint8_t *in_buf, uint32_t in_buf_len);

static void cli_cmd_ftw(int argc, char *argv[])
{
    (void)argc; (void)argv;
    wm_device_t *flash_dev = wm_dt_get_device_by_name("iflash");
    uint8_t wbuf[16] = { 0x5A, 0xA5, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06,
                         0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E };
    uint8_t rbuf[16] = { 0 };
    if (!flash_dev) { wm_cli_printf("no iflash dev\r\n"); return; }
    int wr = wm_drv_iflash_wr_with_erase_private(flash_dev, 0x1F00, wbuf, sizeof(wbuf));
    int rd = wm_drv_flash_read(flash_dev, 0x1F00, rbuf, sizeof(rbuf));
    wm_cli_printf("private write rc=%d, read rc=%d\r\n", wr, rd);
    wm_cli_printf("wrote: ");
    for (int i = 0; i < 16; i++) wm_cli_printf("%02x ", wbuf[i]);
    wm_cli_printf("\r\nread : ");
    for (int i = 0; i < 16; i++) wm_cli_printf("%02x ", rbuf[i]);
    wm_cli_printf("\r\n%s\r\n", memcmp(wbuf, rbuf, 16) == 0 ? "MATCH - write works" : "MISMATCH - write broken");
}

WM_CLI_CMD_DEFINE(ftw, cli_cmd_ftw, raw private write probe at 0x1F00, ftw);
static void cli_cmd_version(int argc, char *argv[])
{
    (void)argc; (void)argv;
    uint8_t mac[6] = { 0 };
    wm_ft_get_mac_addr(mac);
    wm_cli_printf("firmware : %s\r\n", FW_VERSION);
    wm_cli_printf("built    : %s %s\r\n", __DATE__, __TIME__);
    wm_cli_printf("uptime   : %u s\r\n",
                  (unsigned)(xTaskGetTickCount() * portTICK_PERIOD_MS / 1000));
    wm_cli_printf("ft mac   : %02x:%02x:%02x:%02x:%02x:%02x\r\n",
                  mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    wm_cli_printf("wifi sta : %d\r\n", (int)wm_nm_get_wifi_station_state());
    wm_cli_printf("last temp: %.1f C\r\n", g_last_temp);
    wm_cli_printf("led      : %s\r\n", g_led_on ? "ON" : "OFF");
}

static void cli_cmd_temp(int argc, char *argv[])
{
    (void)argc; (void)argv;
    wm_cli_printf("chip temp: %.1f C (last report)\r\n", g_last_temp);
}

static void cli_cmd_led(int argc, char *argv[])
{
    if (argc < 2) {
        wm_cli_printf("usage: led on|off|toggle\r\n");
        return;
    }
    if      (!strcasecmp(argv[1], "on"))     g_led_cmd = 1;
    else if (!strcasecmp(argv[1], "off"))    g_led_cmd = 0;
    else if (!strcasecmp(argv[1], "toggle")) g_led_cmd = 2;
    else { wm_cli_printf("unknown arg: %s\r\n", argv[1]); return; }
    wm_cli_printf("led cmd queued\r\n");
}

static void cli_cmd_ft(int argc, char *argv[])
{
    (void)argc; (void)argv;
    wm_device_t *flash_dev = wm_dt_get_device_by_name("iflash");
    uint32_t magic0 = 0, magic1 = 0, cal_flag = 0;
    int32_t freq = 0;
    uint8_t mac[6] = { 0 };
    if (flash_dev) {
        wm_drv_flash_read(flash_dev, 0, (uint8_t *)&magic0, 4);
        wm_drv_flash_read(flash_dev, 0x1000, (uint8_t *)&magic1, 4);
    }
    wm_ft_get_mac_addr(mac);
    wm_ft_rf_cal_finish_op((uint8_t *)&cal_flag, 0);
    wm_ft_freq_err_op((uint8_t *)&freq, 0);
    wm_cli_printf("ft copy0 magic: %08x (%s)\r\n", magic0,
                  magic0 == 0xA0FFFF9FUL ? "OK" : "BAD");
    wm_cli_printf("ft copy1 magic: %08x (%s)\r\n", magic1,
                  magic1 == 0xA0FFFF9FUL ? "OK" : "BAD");
    wm_cli_printf("ft wifi mac   : %02x:%02x:%02x:%02x:%02x:%02x\r\n",
                  mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    wm_cli_printf("rf cal flag   : %u\r\n", (unsigned)cal_flag);
    wm_cli_printf("rf freq err   : %d Hz\r\n", (int)freq);
}

static void cli_cmd_ftfix(int argc, char *argv[])
{
    (void)argc; (void)argv;
    wm_cli_printf("ft repair attempt...\r\n");
    ft_repair();
    cli_cmd_ft(0, NULL);
}

WM_CLI_CMD_DEFINE(ftfix, cli_cmd_ftfix, retry ft repair now, ftfix);
WM_CLI_CMD_DEFINE(fw, cli_cmd_version, show firmware and status, fw);
WM_CLI_CMD_DEFINE(temp, cli_cmd_temp, show last chip temperature, temp);
WM_CLI_CMD_DEFINE(led, cli_cmd_led, control led on off toggle, led <on|off|toggle>);
WM_CLI_CMD_DEFINE(ft, cli_cmd_ft, dump ft partition status, ft);

int main(void)
{
    led_init();
    boot_blink();                 /* 开机自检：LED 闪 3 下 */

    if (!ft_valid()) {            /* ft 缺失 → 尝试修复；成功才重启，失败留在 CLI 继续诊断 */
        ft_repair();
        if (ft_valid()) {
            wm_log_info("ft repaired, rebooting for clean RF init");
            vTaskDelay(pdMS_TO_TICKS(300));
            NVIC_SystemReset();
        }
        wm_log_error("ft repair FAILED - continue (wifi will not work)");
    }

    wm_log_info("neptune temp node %s built %s %s", FW_VERSION, __DATE__, __TIME__);

#if CONFIG_APP_WIFI_ENABLE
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
#else
    wm_log_warn("APP_WIFI_ENABLE=n: wifi/mqtt skipped (serial-only diag build)");
#endif

    xTaskCreate(sensor_task, "sensor", SENSOR_TASK_STACK, NULL, SENSOR_TASK_PRIO, NULL);

    return 0;
}
