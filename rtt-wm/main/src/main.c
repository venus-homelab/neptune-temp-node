/*
 * temp_rtt: WM_IoT_SDK 原生构建 + RT-Thread Nano 内核
 *
 * 2026-12-09 劫持方案：wm_start 不再启动 FreeRTOS 调度器，直接调 main()，
 * Nano 独占 CPU（tspend 强符号归 Nano，见 context_x804.s）。
 * 日志走裸 UART bt_str（wm_log 依赖的 FreeRTOS 日志任务不会运行）。
 *
 * 打点表见 boot_trace.c 头注释。
 */
#include <stdio.h>
#include <string.h>
#include "wm_drv_gpio.h"
#include "rtthread.h"

extern void rt_hw_board_init(void);
extern void bt_mark(char c);
extern void bt_str(const char *s);
extern void bt_putc(char c);
extern void bt_hex(unsigned int v);
extern void bt_dump_flags(void);
extern volatile unsigned int bt_f_restore, bt_f_save, bt_f_led;
extern int bt_getc_timeout(uint8_t *c, uint32_t loops);
#include "wm_ota_ops.h"
#include "wm_partition_table.h"
#include "wm_drv_adc.h"
extern int wm_partition_table_init(void);

/* isr.c 的 CORET 钩子：Nano 就绪前不打——timer 链表未初始化时
 * rt_tick_increase 会走零链表/NULL thread，今天上午的静默悬案之一 */
static volatile int nano_tick_ready = 0;
int user_tick_mode = 1;   /* 强符号：isr.c 跳过 xPortSysTickHandler */
void user_tick_hook(void)
{
    extern void SysTick_Handler(void);
    static int first_tick = 1;

    if (nano_tick_ready) {
        if (first_tick) {
            first_tick = 0;
            bt_mark('K');   /* 首个 post-switch tick：tick ISR 活着 */
        }
        SysTick_Handler();   /* board.c: rt_interrupt_enter + rt_tick_increase + leave */
    }
}

static struct rt_thread led_thread;
static char led_stack[512];
static wm_device_t *g_adc_dev = NULL;   /* 温度传感器（ADC）设备 */

/* PB8 裸寄存器：GPIOB base=0x40011400，data=+0x00，data_en=+0x04，PB8=bit8。
 * 绕开 wm_drv_gpio 的 FreeRTOS mutex——劫持态（调度器未启动）下
 * mutex_acquire(WAIT_TIME_MAX) 会永久阻塞（2026-12-09 LED 常亮实锤） */
#define PB8_DATA     (*(volatile uint32_t *)0x40011400u)
#define PB8_DATAEN   (*(volatile uint32_t *)0x40011404u)
#define PB8_BIT      (1u << 8)

static void led_entry(void *p)
{
    int i = 0;
    PB8_DATAEN |= PB8_BIT;   /* 允许读写 PB8 */
    bt_f_led = 1;            /* led 线程进入（flag 直写） */
    while (1) {
        bt_str("\r\n[node] tick ");
        /* 十进制计数（证明 tick 周期性驱动，而不是只打一行） */
        unsigned v = (unsigned)i++;
        char buf[11];
        int n = 0;
        if (v == 0) buf[n++] = '0';
        while (v) { buf[n++] = (char)('0' + v % 10); v /= 10; }
        while (n) bt_putc(buf[--n]);

        /* v25 移植：片内温度传感器（毫摄氏度 → xx.xx°C） */
        if (g_adc_dev) {
            int t = 0;
            if (wm_drv_thermal_sensor_read_temperature(g_adc_dev, &t) == 0) {
                bt_str(" temp=");
                bt_num(t / 1000); bt_putc('.'); bt_num(t % 1000);
            } else {
                bt_str(" temp=ERR");
            }
        }

        PB8_DATA &= ~PB8_BIT;   /* 亮（低电平） */
        bt_f_led = 2;           /* mdelay 前 */
        rt_thread_mdelay(500);
        bt_f_led = 3;           /* mdelay 后（若卡死则停在此前的 2） */
        PB8_DATA |= PB8_BIT;    /* 灭 */
        rt_thread_mdelay(500);
    }
}

/* CORET 由 wm_sys_clk_set(SysTick_Config) 配好（时钟一致），不再手动改 reload */

/* ===== 串口自升级：upd:<size>\n → xmodem-1k 收 ota.img → 写升级区 → reboot =====
 * 数据格式 = temp_rtt_ota.img（0xA0FFFF9F 压缩镜像，ops_write 首块校验 magic）。
 * 末块 padding 靠 PC 通告的 total_size 截断，保 ops_end 的 CRC 校验通过。 */
#define XSOH  0x01
#define XSTX  0x02
#define XEOT  0x04
#define XACK  0x06
#define XNAK  0x15
#define XC    0x43
#define XBLK  1024

static uint16_t xcrc16(const uint8_t *p, unsigned int n)
{
    uint16_t crc = 0;

    while (n--) {
        crc ^= (uint16_t)(*p++) << 8;
        for (int i = 0; i < 8; i++) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

static void ota_xmodem_recv(unsigned int total_size)
{
    wm_ota_ops_ctx_t octx;
    static uint8_t blk[4 + XBLK + 2];   /* STX+seq+~seq+1024+crc16 */
    unsigned int file_pos = 0;          /* 文件位置（含 64B header） */
    unsigned int wrote = 0;
    uint8_t expect = 1, blk_type = 0;
    unsigned int in_blk = 0, blk_len = 0;
    int phase = 0;                      /* 0=等起始 1=收块 */
    uint32_t idle = 0;
    uint8_t c;

    if (wm_ota_ops_get_ota_partition(&octx) != 0) { bt_str("[ota] no part\r\n"); return; }
    if (wm_ota_ops_begin(&octx, OTA_WITH_SEQUENTIAL_WRITES) != 0) { bt_str("[ota] begin fail\r\n"); return; }
    bt_str("\r\n[ota] READY - start xmodem-1k now\r\n");

    while (1) {
        if (!bt_getc_timeout(&c, 60000)) {          /* ~30ms */
            if (phase == 0) bt_putc(XC);
            if (++idle > 2000) { bt_str("\r\n[ota] timeout 60s\r\n"); return; }
            continue;
        }
        idle = 0;
        if (phase == 0) {
            if (c == XSTX || c == XSOH) {
                blk_type = c; blk[0] = c; in_blk = 1;
                blk_len = (blk_type == XSTX) ? (3u + XBLK + 2u) : (3u + 128u + 2u);
                phase = 1;
            }
            continue;
        }
        blk[in_blk++] = c;
        if (in_blk < blk_len) continue;

        /* 块收满 */
        unsigned int data_len = (blk_type == XSTX) ? XBLK : 128u;
        uint8_t seq = blk[1], seq_inv = blk[2];
        uint8_t *data = &blk[3];
        uint16_t crc_rx = (uint16_t)((blk[3 + data_len] << 8) | blk[3 + data_len + 1]);

        if (seq_inv != (uint8_t)(0xFFu - seq) || crc_rx != xcrc16(data, data_len)) {
            bt_putc(XNAK); phase = 0; continue;      /* 坏块：等重发 */
        }
        if (seq == (uint8_t)(expect - 1)) { bt_putc(XACK); phase = 0; continue; }  /* 重复块 */
        if (seq != expect) { bt_putc(XNAK); phase = 0; continue; }

        /* 有效新块：按 total_size 截断 padding 后写入 */
        unsigned int remain = (file_pos < total_size) ? (total_size - file_pos) : 0u;
        unsigned int wr = (data_len > remain) ? remain : data_len;
        if (wr > 0) {
            if (wm_ota_ops_write(&octx, data, wr) != 0) { bt_putc(XNAK); phase = 0; continue; }
            wrote += wr;
        }
        file_pos += data_len;
        expect++;
        bt_putc(XACK);
        phase = 0;

        if (file_pos >= total_size) {
            if (wm_ota_ops_end(&octx) != 0) { bt_str("\r\n[ota] end/crc FAIL\r\n"); return; }
            bt_str("\r\n[ota] written "); bt_num(wrote);
            bt_str(" bytes, rebooting\r\n");
            wm_ota_ops_reboot();
        }
    }
}

static struct rt_thread ota_thread;
static char ota_stack[1024];

/* 行缓冲命令解析：temp / ver / upd:<size>（\n 结尾） */
static char cmd_line[32];
static unsigned int cmd_pos = 0;

static void ota_cmd_exec(const char *line)
{
    if (strncmp(line, "upd:", 4) == 0) {
        unsigned int size = 0;
        const char *s = line + 4;
        while (*s >= '0' && *s <= '9') { size = size * 10u + (unsigned)(*s - '0'); s++; }
        bt_str("\r\n[ota] upd cmd, size="); bt_num(size); bt_str("\r\n");
        if (size) ota_xmodem_recv(size);
    } else if (strcmp(line, "temp") == 0) {
        if (!g_adc_dev) { bt_str("\r\n[cmd] adc not ready\r\n"); return; }
        int t = 0;
        if (wm_drv_thermal_sensor_read_temperature(g_adc_dev, &t) == 0) {
            bt_str("\r\n[cmd] temp=");
            bt_num(t / 1000); bt_putc('.'); bt_num(t % 1000);
            bt_str(" C\r\n");
        } else {
            bt_str("\r\n[cmd] temp=ERR\r\n");
        }
    } else if (strcmp(line, "ver") == 0) {
        char ver[16] = {0};
        bt_str("\r\n[cmd] ver=");
        if (wm_ota_ops_get_version(ver) == 0) bt_str(ver);
        else bt_str("unknown");
        bt_str("\r\n");
    } else if (line[0]) {
        bt_str("\r\n[cmd] ? ");
        bt_str(line);
        bt_str(" (cmds: temp|ver|upd:<size>)\r\n");
    }
}

static void ota_entry(void *p)
{
    uint32_t smoke = 0;

    while (1) {
        uint8_t c;
        if (!bt_getc_timeout(&c, 20000)) continue;   /* ~10ms 轮询 */

        if (c == '\n' || c == '\r') {
            cmd_line[cmd_pos] = 0;
            ota_cmd_exec(cmd_line);
            cmd_pos = 0;
            continue;
        }
        if (cmd_pos < sizeof(cmd_line) - 1) {
            cmd_line[cmd_pos++] = (char)c;
        } else {
            cmd_pos = 0;   /* 溢出丢弃 */
        }

        /* 一次性线程上下文冒烟：确认驱动 API 在 Nano 线程可用 */
        if (smoke == 0) {
            smoke = 1;
            wm_ota_ops_ctx_t octx;
            int r = wm_ota_ops_get_ota_partition(&octx);
            bt_str("[ota] thread smoke: "); bt_num(r == 0 ? 1 : 0); bt_str("\r\n");
        }
    }
}

int main(void)
{
    bt_mark('Z');   /* boot trace: reached temp_rtt main() */
    bt_str("\r\n[rtt] nano boot\r\n");

    /* OTA 只读自检：验证 ops API 在 Nano 上下文可用（不擦写） */
    {
        /* 劫持跳过了 wm_start_task 里的三件套：flash 驱动 → 分区表 → dt */
        extern wm_device_t *wm_drv_flash_init(const char *dev_name);
        wm_drv_flash_init("iflash");
        wm_partition_table_init();
        wm_ota_ops_ctx_t octx;
        char ver[16] = {0};
        wm_partition_item_t pitem = {0};
        int r1 = wm_partition_table_find("app", &pitem);
        int r2 = wm_partition_table_find("app_ota", &pitem);
        bt_str("[ota] find app=");
        bt_num(r1 == 0 ? 1 : 0);
        bt_str(" app_ota=");
        bt_num(r2 == 0 ? 1 : 0);
        bt_str("\r\n");
        if (wm_ota_ops_get_ota_partition(&octx) == 0) {
            bt_str("[ota] app=0x"); bt_hex(octx.app_addr);
            bt_str("/"); bt_num(octx.app_size);
            bt_str(" ota=0x"); bt_hex(octx.app_ota_addr);
            bt_str("/"); bt_num(octx.app_ota_size);
            bt_str("\r\n");
        }
        if (wm_ota_ops_get_version(ver) == 0) {
            bt_str("[ota] version="); bt_str(ver); bt_str("\r\n");
        }
    }

    rt_hw_board_init();
    rt_system_tick_init();
    rt_system_timer_init();
    rt_system_scheduler_init();
    /* Nano 不跑 rt_components_system_init，idle 线程必须手动建——
     * 否则 led 挂起后 ready 队列空，调度器越界挑线程直接崩（2026-12-09 实锤） */
    rt_thread_idle_init();

    /* LED 针脚配置为输出（GPIO 驱动已在 soc_init 阶段初始化好） */
    wm_drv_gpio_iomux_func_sel(WM_GPIO_NUM_24, WM_GPIO_IOMUX_FUN5);
    wm_drv_gpio_set_dir(WM_GPIO_NUM_24, WM_GPIO_DIR_OUTPUT);

    /* v25 移植：片内温度传感器（ADC 驱动，dt 设备 "adc"） */
    g_adc_dev = wm_drv_adc_init("adc");
    bt_str("[node] adc init=");
    bt_num(g_adc_dev ? 1 : 0);
    bt_str("\r\n");

    /* 优先级必须 < RT_THREAD_PRIORITY_MAX(8)！原值 25 越界写
     * priority_table[25] 踩内存 + __rt_ffs 永远挑中 idle（2026-12-09 实锤） */
    rt_thread_init(&led_thread, "led", led_entry, RT_NULL,
                   led_stack, sizeof(led_stack), 3, 10);
    rt_thread_startup(&led_thread);

    /* OTA 监听线程：轮询 upd:<size> 命令（优先级低于 led） */
    rt_thread_init(&ota_thread, "ota", ota_entry, RT_NULL,
                   ota_stack, sizeof(ota_stack), 4, 10);
    rt_thread_startup(&ota_thread);

    bt_str("\r\n[rtt] scheduler starting\r\n");
    nano_tick_ready = 1;   /* tick 从此驱动 Nano 时基（就绪位在调度器启动前一刻打开） */
    rt_system_scheduler_start();

    while (1) { }
    return 0;
}
