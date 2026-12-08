/*
 * RT-Thread Nano board 层（W800 / WM_IoT_SDK 原生构建版）
 * 去除老 W806 SDK 的 wm_hal 依赖，板级初始化由 main.c 用 WM_IoT_SDK API 完成
 */
#include <stdint.h>
#include <rthw.h>
#include <rtthread.h>

#if defined(RT_USING_USER_MAIN) && defined(RT_USING_HEAP)
#define RT_HEAP_SIZE 1024*10
static uint32_t rt_heap[RT_HEAP_SIZE];
RT_WEAK void *rt_heap_begin_get(void) { return rt_heap; }
RT_WEAK void *rt_heap_end_get(void) { return rt_heap + RT_HEAP_SIZE; }
#endif

void rt_hw_board_init(void)
{
#ifdef RT_USING_COMPONENTS_INIT
    rt_components_board_init();
#endif
#ifdef RT_USING_HEAP
    rt_system_heap_init(rt_heap_begin_get(), rt_heap_end_get());
#endif
}

void SysTick_Handler(void)
{
    rt_interrupt_enter();
    rt_tick_increase();
    rt_interrupt_leave();
}
