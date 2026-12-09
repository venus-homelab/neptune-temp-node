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
/* context_x804.s/cpu.c 的切换状态变量（诊断用） */
extern rt_uint32_t rt_interrupt_from_thread, rt_interrupt_to_thread;
extern rt_uint32_t rt_thread_switch_interrupt_flag;

/* isr.c 的 CORET 钩子：Nano 就绪前不打——timer 链表未初始化时
 * rt_tick_increase 会走零链表/NULL thread，今天上午的静默悬案之一 */
static volatile int nano_tick_ready = 0;
int user_tick_mode = 1;   /* 强符号：isr.c 跳过 xPortSysTickHandler */
void user_tick_hook(void)
{
    extern void SysTick_Handler(void);
    static int first_tick = 1;
    static int dump_cnt = 0;

    if (nano_tick_ready) {
        if (first_tick) {
            first_tick = 0;
            bt_mark('K');   /* 首个 post-switch tick：tick ISR 活着 */
        }
        SysTick_Handler();   /* board.c: rt_interrupt_enter + rt_tick_increase + leave */

        /* 每 1000 tick dump 一次诊断 flag（tick ISR 上下文能打印） */
        if (++dump_cnt >= 1000) {
            dump_cnt = 0;
            bt_dump_flags();
        }
    }
}

static struct rt_thread led_thread;
static char led_stack[512];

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
        bt_str("\r\n[led] tick ");
        /* 十进制计数（证明 tick 周期性驱动，而不是只打一行） */
        unsigned v = (unsigned)i++;
        char buf[11];
        int n = 0;
        if (v == 0) buf[n++] = '0';
        while (v) { buf[n++] = (char)('0' + v % 10); v /= 10; }
        while (n) bt_putc(buf[--n]);

        PB8_DATA &= ~PB8_BIT;   /* 亮（低电平） */
        bt_f_led = 2;           /* mdelay 前 */
        rt_thread_mdelay(500);
        bt_f_led = 3;           /* mdelay 后（若卡死则停在此前的 2） */
        PB8_DATA |= PB8_BIT;    /* 灭 */
        rt_thread_mdelay(500);
    }
}

/* CORET 由 wm_sys_clk_set(SysTick_Config) 配好（时钟一致），不再手动改 reload */

int main(void)
{
    bt_mark('Z');   /* boot trace: reached temp_rtt main() */
    bt_str("\r\n[rtt] nano boot\r\n");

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

    /* 优先级必须 < RT_THREAD_PRIORITY_MAX(8)！原值 25 越界写
     * priority_table[25] 踩内存 + __rt_ffs 永远挑中 idle（2026-12-09 实锤） */
    rt_thread_init(&led_thread, "led", led_entry, RT_NULL,
                   led_stack, sizeof(led_stack), 3, 10);

    /* 诊断：初始帧探针 */
    bt_str("\r\n[dbg] &led=");          bt_hex((unsigned int)&led_thread);
    bt_str(" sp=");                     bt_hex((unsigned int)led_thread.sp);
    {
        unsigned int *f = (unsigned int *)led_thread.sp;
        bt_str("\r\n[dbg] frame[0](epc)="); bt_hex(f[0]);
        bt_str(" [1](epsr)=");              bt_hex(f[1]);
        bt_str(" [2](r4)=");                bt_hex(f[2]);
        bt_str(" [43](lr)=");               bt_hex(f[43]);
    }
    rt_thread_startup(&led_thread);
    bt_str("\r\n[dbg] after startup: sp="); bt_hex((unsigned int)led_thread.sp);
    bt_str(" stat=");                       bt_hex(led_thread.stat);
    bt_str(" flag=");                       bt_hex(rt_thread_switch_interrupt_flag);
    bt_str(" to=");                         bt_hex(rt_interrupt_to_thread);
    bt_str(" from=");                       bt_hex(rt_interrupt_from_thread);

    bt_str("\r\n[rtt] scheduler starting\r\n");
    nano_tick_ready = 1;   /* tick 从此驱动 Nano 时基（就绪位在调度器启动前一刻打开） */
    rt_system_scheduler_start();

    while (1) { }
    return 0;
}
