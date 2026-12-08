/*
 * temp_rtt: WM_IoT_SDK 原生构建 + RT-Thread Nano 内核
 */
#include <stdio.h>
#include <string.h>
#include "wm_drv_gpio.h"
#include "rtthread.h"

#define LOG_TAG "temp_rtt"
#include "wm_log.h"

extern void rt_hw_board_init(void);

static struct rt_thread led_thread;
static char led_stack[512];
static void led_entry(void *p)
{
    while (1) {
        wm_log_info("led tick");
        wm_drv_gpio_data_reset(WM_GPIO_NUM_24);   /* PB8 板载LED 低电平亮 */
        rt_thread_mdelay(500);
        wm_drv_gpio_data_set(WM_GPIO_NUM_24);
        rt_thread_mdelay(500);
    }
}

static char main_stack[1024];

int main(void)
{
    wm_log_info("temp_rtt main enter");

    rt_hw_board_init();
    rt_system_tick_init();
    rt_system_timer_init();
    rt_system_scheduler_init();

    /* LED 针脚配置为输出 */
    wm_drv_gpio_iomux_func_sel(WM_GPIO_NUM_24, WM_GPIO_IOMUX_FUN5);
    wm_drv_gpio_set_dir(WM_GPIO_NUM_24, WM_GPIO_DIR_OUTPUT);

    rt_thread_init(&led_thread, "led", led_entry, RT_NULL,
                   led_stack, sizeof(led_stack), 25, 10);
    rt_thread_startup(&led_thread);

    wm_log_info("scheduler starting...");
    rt_system_scheduler_start();

    while (1) { }
    return 0;
}
