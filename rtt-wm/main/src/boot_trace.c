/*
 * boot_trace.c — W800 启动链裸 UART0 打点（temp_rtt 静默排查用）
 *
 * 特点：
 *  - 无全局/静态状态：可在 reset_handler 里（bss 清零前）安全调用
 *  - 直接写 UART0 寄存器（bootloader 已配好 115200 8N1）
 *  - TX FIFO 满时带超时防死等（UART 死了也只丢字符不挂死）
 *
 * 打点表：
 *  R=reset入口(sp就绪) v=向量表拷贝完 d=data拷贝完 b=bss清完
 *  c=cpu_init完  S=soc_init完
 *  W=wm_start入口 1=hal_irq后 2=clock后 3=soc_basic后 4=sys_init(os+CORET)后
 *  5=libc后 T=task_create后 G=调度器启动前 g=调度器返回(正常不可达)
 *  M=wm_start_task入口(首个FreeRTOS任务在跑!) U=uart驱动后 F=flash后
 *  P=分区表后 N=nvs后 D=设备树auto后 C=组件init后 m=即将进main
 *  Z=temp_rtt main() 第一行
 */
#include <stdint.h>

#define BT_UART0_BASE    0x40010600u
#define BT_FIFO_STATUS   (*(volatile uint32_t *)(BT_UART0_BASE + 0x1Cu))
#define BT_TX_WINDOW     (*(volatile uint32_t *)(BT_UART0_BASE + 0x20u))

/* RCC 时钟使能寄存器（0x40000E00），bit1 = UART0 门控。
 * wm_soc_basic_init 会把 UART0 时钟关掉（mask 含 UART0_GATE_EN），
 * 裸打点必须自己把钟开回来，否则写入无效。 */
#define BT_RCC_CLK_EN    (*(volatile uint32_t *)0x40000E00u)
#define BT_RCC_UART0_GATE (1u << 1)

void bt_putc(char c)
{
    uint32_t guard = 2000000u;

    BT_RCC_CLK_EN |= BT_RCC_UART0_GATE;   /* 幂等开钟，每次都保 */

    /* fifo_status[5:0] = txfifo_count，等有空位(<32)，超时则放弃该字符 */
    while (((BT_FIFO_STATUS & 0x3Fu) >= 32u) && --guard) {
    }
    BT_TX_WINDOW = (uint8_t)c;
}

void bt_mark(char c)
{
    bt_putc('\r');
    bt_putc('\n');
    bt_putc(c);
}

void bt_str(const char *s)
{
    while (*s) {
        bt_putc(*s++);
    }
}

void bt_num(unsigned int v)
{
    char buf[11];
    int n = 0;

    if (v == 0) {
        buf[n++] = '0';
    }
    while (v) {
        buf[n++] = (char)('0' + v % 10u);
        v /= 10u;
    }
    while (n) {
        bt_putc(buf[--n]);
    }
}

void bt_hex(unsigned int v)
{
    static const char digits[] = "0123456789abcdef";
    int i;

    bt_putc('0');
    bt_putc('x');
    for (i = 28; i >= 0; i -= 4) {
        bt_putc(digits[(v >> i) & 0xFu]);
    }
}

/* ===== 诊断 flag（线程上下文串口黑洞的替代观测手段）=====
 * 汇编里用纯 st.w 直写（禁调 C 函数——jbsr 会毒死 rte），
 * tick ISR 上下文（已证明能打印）定期 dump。 */
volatile unsigned int bt_f_restore;  /* 1=sp已加载 2=epc/epsr 3=r4-11 4=r15-31 5=fr 6=ipop前 */
volatile unsigned int bt_f_save;     /* 1=进入 2=fr已存 3=r15-31已存 4=sp已写回 */
volatile unsigned int bt_f_led;      /* 1=led进入 2=mdelay前 */

void bt_dump_flags(void)
{
    unsigned int epc, psr;

    /* tick ISR 上下文：EPC = 被中断的主流程 PC（主流程卡在哪一目了然） */
    __asm volatile("mfcr %0, epc" : "=r"(epc));
    __asm volatile("mfcr %0, psr" : "=r"(psr));

    bt_str("\r\n[flg] rst=");
    bt_num(bt_f_restore);
    bt_str(" save=");
    bt_num(bt_f_save);
    bt_str(" led=");
    bt_num(bt_f_led);
    bt_str(" pc=");
    bt_hex(epc);
    bt_str(" psr=");
    bt_hex(psr);
}
