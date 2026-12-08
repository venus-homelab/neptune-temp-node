/*
 * Neptune SSD1306 OLED (128x64, SPI) 驱动 v6
 * 接线（大哥 4 线 SPI OLED 标准 7Pin）：D0/SCLK=PB1, D1/SDIN=PB3, RES=PB2, DC=PB5, CS=PB0
 * init 参数沿用 ECBM 项目实测配置（对比度255/电荷泵0x14/SYSCLK 0xF0，2026-11-30 验证无雪花）
 * 页寻址 + 1KB 显存缓冲 + 整帧刷新
 * 显示：温度大数字 + LED 状态（MQTT neptune/cmd/lcd 可切方向/开关屏）
 */
#include "lcd_probe.h"
#include "wm_drv_gpio.h"
#include "wm_log.h"
#include <string.h>
#include <stdio.h>

/* 引脚（PA0-15=0-15，PB0=16 起） */
#define PIN_CLK  WM_GPIO_NUM_26   /* PB10 D0/SCLK（v12 换脚） */
#define PIN_MOSI WM_GPIO_NUM_23   /* PB7  D1/SDIN（2026-12-08 二次 wiretest 全针实测：右排 PB7 针真身=GPIO23，丝印为真） */
#define PIN_RES  WM_GPIO_NUM_22   /* PB6  RES     */
#define PIN_DC   WM_GPIO_NUM_27   /* PB11 DC      */
#define PIN_CS   WM_GPIO_NUM_16   /* PB0  CS（大哥实测接在 PB0） */

#define OLED_W   128
#define OLED_H   64
#define OLED_PAGES 8

/* 5x7 经典字模（每字符 5 字节竖排 + 1 空列），索引: ' ' : . 0-9 A-Z */
static const uint8_t font6x8[40][6] = {
    {0x00,0x00,0x00,0x00,0x00,0x00}, /* ' '  */
    {0x00,0x36,0x36,0x36,0x00,0x00}, /* ':'  */
    {0x00,0x60,0x60,0x00,0x00,0x00}, /* '.'  */
    {0x00,0x00,0x00,0x00,0x00,0x00}, /* '-'  */
    {0x7E,0x11,0x11,0x11,0x7E,0x00}, /* '0'  */
    {0x00,0x42,0x7F,0x40,0x00,0x00}, /* '1'  */
    {0x62,0x51,0x51,0x49,0x46,0x00}, /* '2'  */
    {0x21,0x41,0x45,0x4B,0x31,0x00}, /* '3'  */
    {0x18,0x14,0x12,0x7F,0x10,0x00}, /* '4'  */
    {0x27,0x45,0x45,0x45,0x39,0x00}, /* '5'  */
    {0x3C,0x4A,0x49,0x49,0x30,0x00}, /* '6'  */
    {0x01,0x71,0x09,0x05,0x03,0x00}, /* '7'  */
    {0x36,0x49,0x49,0x49,0x36,0x00}, /* '8'  */
    {0x06,0x49,0x49,0x29,0x1E,0x00}, /* '9'  */
    {0x7E,0x09,0x09,0x09,0x7E,0x00}, /* 'A'  */
    {0x7F,0x49,0x49,0x36,0x00,0x00}, /* 'B'  */
    {0x3E,0x41,0x41,0x22,0x00,0x00}, /* 'C'  */
    {0x7F,0x01,0x01,0x01,0x7E,0x00}, /* 'D'  */
    {0x7F,0x49,0x49,0x41,0x00,0x00}, /* 'E'  */
    {0x7F,0x09,0x09,0x01,0x00,0x00}, /* 'F'  */
    {0x3E,0x41,0x49,0x7A,0x00,0x00}, /* 'G'  */
    {0x7F,0x08,0x08,0x7F,0x00,0x00}, /* 'H'  */
    {0x00,0x41,0x7F,0x41,0x00,0x00}, /* 'I'  */
    {0x20,0x40,0x41,0x3F,0x01,0x00}, /* 'J'  */
    {0x7F,0x08,0x14,0x22,0x41,0x00}, /* 'K'  */
    {0x7F,0x40,0x40,0x40,0x00,0x00}, /* 'L'  */
    {0x7F,0x02,0x0C,0x02,0x7F,0x00}, /* 'M'  */
    {0x7F,0x04,0x08,0x10,0x7F,0x00}, /* 'N'  */
    {0x3E,0x41,0x41,0x3E,0x00,0x00}, /* 'O'  */
    {0x7F,0x09,0x09,0x06,0x00,0x00}, /* 'P'  */
    {0x3E,0x41,0x51,0x21,0x5E,0x00}, /* 'Q'  */
    {0x7F,0x09,0x19,0x29,0x46,0x00}, /* 'R'  */
    {0x26,0x49,0x49,0x49,0x32,0x00}, /* 'S'  */
    {0x01,0x01,0x7F,0x01,0x01,0x00}, /* 'T'  */
    {0x3F,0x40,0x40,0x3F,0x00,0x00}, /* 'U'  */
    {0x1F,0x20,0x40,0x20,0x1F,0x00}, /* 'V'  */
    {0x7F,0x20,0x18,0x20,0x7F,0x00}, /* 'W'  */
    {0x63,0x14,0x08,0x14,0x63,0x00}, /* 'X'  */
    {0x03,0x04,0x78,0x04,0x03,0x00}, /* 'Y'  */
    {0x61,0x51,0x49,0x45,0x43,0x00}, /* 'Z'  */
};

static uint8_t oled_buf[OLED_PAGES][OLED_W];  /* 显存：8 页 × 128 列，每字节竖 8 像素 */

static int dir_mode = 0;   /* ECBM 验证时未写方向命令，保持一致 */  /* 0=不设方向 1=A1 2=C8 3=A1+C8（0.96" 模块标准正向） */

/* ---------- 底层 ---------- */
static void gp_hi(int pin) { wm_drv_gpio_data_set((wm_gpio_num_t)pin); }
static void gp_lo(int pin) { wm_drv_gpio_data_reset((wm_gpio_num_t)pin); }
static void gpio_rearm(void);
static void delay_ms(int ms)
{
    volatile int i;
    while (ms--) { i = 4000; while (i--); }
}

static void spi_slow(void) { volatile int i = 3000; while (i--); }   /* v24b：×10，弱驱动 RC 充电到 99% */
/* v24：MOSI 弱驱动——GPIO23(PB7) 输出驱动失效（实测），改用"输入+内部上拉/下拉切换"
   输出 1/0（45kΩ 弱驱动；屏输入阻抗 MΩ 级、SPI 10kHz，完全够）。CLK 仍用活针推挽。 */
static void mosi_weak(int v)
{
    volatile uint32_t *gb = (volatile uint32_t *)0x40011400;   /* GPIOB base */
    if (v) { gb[3] |=  (1u << 7); gb[7] &= ~(1u << 7); }  /* pull_en bit7=1（上拉→3.3V） */
    else   { gb[3] &= ~(1u << 7); gb[7] |=  (1u << 7); }  /* dn_ena bit7=1（下拉→0V）   */
}
static void spi_byte(uint8_t b)
{
    for (int i = 7; i >= 0; i--) {
        mosi_weak((b >> i) & 1);  /* MOSI 弱置位（寄存器直写，含稳定时间） */
        gp_lo(PIN_CLK);           /* 下降沿：屏采样 SDIN */
        spi_slow();
        gp_hi(PIN_CLK);           /* 回到空闲高（CPOL=1） */
        spi_slow();
    }
}

static void cmd(uint8_t c)
{
    gpio_rearm();
    gp_lo(PIN_CS); gp_lo(PIN_DC);
    spi_byte(c);
    gp_hi(PIN_DC); gp_hi(PIN_CS);
}

static void dat(uint8_t d)
{
    gpio_rearm();
    gp_lo(PIN_CS); gp_hi(PIN_DC);
    spi_byte(d);
    gp_hi(PIN_CS);
}

/* 防御：每次通信前重设 iomux+方向（防 device_table 的 uart/pwm/spim 抢脚）
   v24：PIN_MOSI(PB7) 特判——输出驱动失效，改为 FUN5+INPUT+浮空（弱驱动走 pull 寄存器） */
static void gpio_rearm(void)
{
    int pins[] = {PIN_CLK, PIN_MOSI, PIN_RES, PIN_DC, PIN_CS};
    for (int i = 0; i < 5; i++) {
        wm_drv_gpio_iomux_func_sel((wm_gpio_num_t)pins[i], WM_GPIO_IOMUX_FUN5);
        if (pins[i] == PIN_MOSI) {
            wm_drv_gpio_set_dir((wm_gpio_num_t)pins[i], WM_GPIO_DIR_INPUT);
            mosi_weak(1);   /* 空闲态弱上拉=1 */
        } else {
            wm_drv_gpio_set_dir((wm_gpio_num_t)pins[i], WM_GPIO_DIR_OUTPUT);
        }
    }
}

static void oled_set_pos_raw(uint8_t page, uint8_t col)
{
    cmd(0xB0 | page);
    cmd(0x10 | ((col >> 4) & 0x0F));
    cmd(col & 0x0F);
}

static void gpio_init(void)
{
    wm_drv_gpio_init("gpio");
    int pins[] = {PIN_CLK, PIN_MOSI, PIN_RES, PIN_DC, PIN_CS};
    for (int i = 0; i < 5; i++) {
        wm_drv_gpio_iomux_func_sel((wm_gpio_num_t)pins[i], WM_GPIO_IOMUX_FUN5);
        if (pins[i] == PIN_MOSI) {
            wm_drv_gpio_set_dir((wm_gpio_num_t)pins[i], WM_GPIO_DIR_INPUT);
            mosi_weak(1);
        } else {
            wm_drv_gpio_set_dir((wm_gpio_num_t)pins[i], WM_GPIO_DIR_OUTPUT);
        }
    }
}

/* ---------- init（v19：逐条照抄 ECBM oled_init 实测序列） ---------- */
static void oled_hw_init(void)
{
    gp_lo(PIN_RES); delay_ms(100);
    gp_hi(PIN_RES); delay_ms(150);

    cmd(0xAE);            /* oled_off */
    cmd(0xD3); dat(0x00); /* set_offset_logic(0) */
    cmd(0xA1);            /* set_display_mode: SEG remap（ECBM mode=4 → 0xA1） */
    cmd(0xC8);            /* set_display_mode: COM remap（ECBM mode=4 → 0xC8） */
    cmd(0xDA); dat(0x02); /* set_display_mode: com pins（ECBM 用 0x02） */
    cmd(0xA8); dat(0x3F); /* set_com(64-1) */
    cmd(0x21); dat(0); dat(127);   /* set_area 列窗口 */
    cmd(0x22); dat(0); dat(7);     /* set_area 页窗口 */
    cmd(0xD5); dat(0xF0); /* set_clk(OLED_SYSCLK=0xF0) */
    cmd(0x40);            /* set_offset_ram(0) */
    cmd(0x8D); dat(0x14); /* set_dcdc: charge pump ON */
    cmd(0x20); dat(0x00); /* set_address_mode(0x00 页模式) */
    cmd(0xAD); dat(0x30); /* ★ECBM 秘籍：内部基准 IREF，没有它很多屏不亮 */
    cmd(0x81); dat(0xFF); /* set_contrast(255) */
    cmd(0xD9); dat(0xF1); /* set_pcp(0xF1) */
    cmd(0xDB); dat(0x30); /* set_vcomh(0x30) */
    cmd(0xA4);            /* display source: RAM 内容 */
    cmd(0xA6);            /* display LED: 正显 */
    cmd(0xAF);            /* oled_on */

    /* oled_fill(0)：ECBM 同款整屏清零（页模式逐页） */
    for (int p = 0; p < OLED_PAGES; p++) {
        oled_set_pos_raw(p, 0);
        for (int c = 0; c < OLED_W; c++) dat(0x00);
    }
}

/* ---------- 绘制（写显存） ---------- */
static void buf_clear(void) { memset(oled_buf, 0, sizeof(oled_buf)); }

/* 6x8 字符，x 像素列、page 页（0-7） */
static void draw_char6x8(int x, int page, char ch)
{
    int idx = 0;
    if (ch >= '0' && ch <= '9') idx = 4 + (ch - '0');
    else if (ch >= 'A' && ch <= 'Z') idx = 14 + (ch - 'A');
    else if (ch == ':') idx = 1;
    else if (ch == '.') idx = 2;
    else if (ch == '-') idx = 3;
    else idx = 0; /* 空格 */

    for (int col = 0; col < 6; col++) {
        int px = x + col;
        if (px < 0 || px >= OLED_W) continue;
        uint8_t bits = font6x8[idx][col];
        if (page >= 0 && page < OLED_PAGES) oled_buf[page][px] = bits;
    }
}

static void draw_str6x8(int x, int page, const char *s)
{
    while (*s) { draw_char6x8(x, page, *s); x += 6; s++; }
}

/* 6x8 字符放大 scale 倍（scale=4 → 24x32），4 页高 */
static void draw_char_big(int x, int page, char ch, int scale)
{
    int idx = 0;
    if (ch >= '0' && ch <= '9') idx = 4 + (ch - '0');
    else if (ch >= 'A' && ch <= 'Z') idx = 14 + (ch - 'A');
    else if (ch == ':') idx = 1;
    else if (ch == '.') idx = 2;
    else if (ch == '-') idx = 3;
    else idx = 0;

    for (int col = 0; col < 6; col++) {
        for (int row = 0; row < 8; row++) {
            uint8_t bit = (font6x8[idx][col] >> row) & 1;
            if (!bit) continue;
            for (int sx = 0; sx < scale; sx++) {
                for (int sy = 0; sy < scale; sy++) {
                    int px = x + col * scale + sx;
                    int py = page * 8 + row * scale + sy;
                    if (px < 0 || px >= OLED_W || py < 0 || py >= OLED_H) continue;
                    oled_buf[py / 8][px] |= (1 << (py % 8));
                }
            }
        }
    }
}

static void draw_fill_rect(int x0, int page0, int w, int h, int filled)
{
    for (int i = 0; i < w; i++) {
        for (int j = 0; j < h; j++) {
            int px = x0 + i, py = page0 * 8 + j;
            if (px >= OLED_W || py >= OLED_H) continue;
            if (filled) oled_buf[py / 8][px] |= (1 << (py % 8));
            else        oled_buf[py / 8][px] &= ~(1 << (py % 8));
        }
    }
}

static void oled_flush(void)
{
    for (int p = 0; p < OLED_PAGES; p++) {
        oled_set_pos_raw(p, 0);
        for (int c = 0; c < OLED_W; c++) dat(oled_buf[p][c]);
    }
}

/* ---------- 状态页 ---------- */
void oled_show_status(float temp_c, bool led_on)
{
    char line[24];

    buf_clear();
    draw_str6x8(28, 0, "NEPTUNE W800");

    /* 温度大字：XX.XC，4x 放大 = 每字符 24x32，占页 2-5 */
    int t = (int)(temp_c * 10 + (temp_c >= 0 ? 0.5f : -0.5f));
    int neg = (t < 0); if (neg) t = -t;
    snprintf(line, sizeof(line), "%s%d.%dC", neg ? "-" : "", t / 10, t % 10);
    int n = strlen(line);
    int x = (OLED_W - n * 24) / 2;
    for (int i = 0; i < n; i++) draw_char_big(x + i * 24, 2, line[i], 4);

    /* 底部：LED 状态 */
    draw_str6x8(8, 7, led_on ? "LED:ON " : "LED:OFF");
    draw_fill_rect(96, 7, 16, 7, led_on);   /* 亮=实心方块 */
    oled_flush();
}

/* RES 线探针：在 PB2 输出 1Hz 复位脉冲（低100ms/高900ms，90秒），
   屏 RES 已接 PB2 且接线正确时，屏应每秒闪一次（复位） */
void oled_probe_res(void)
{
    char line[16];
    gpio_rearm();
    wm_log_info("RES probe start: touch RES wire to candidate pins");
    for (int t = 1; t <= 60; t++) {
        buf_clear();
        draw_str6x8(30, 0, "PROBE RES");
        snprintf(line, sizeof(line), "T=%d", t);
        draw_str6x8(48, 2, line);
        draw_str6x8(8, 4, "SCREEN BLINKS =");
        draw_str6x8(8, 5, "WIRE IS ON PB2");
        oled_flush();
        gp_lo(PIN_RES); delay_ms(120);   /* 复位脉冲 */
        gp_hi(PIN_RES);
        for (int w = 0; w < 88; w++) { delay_ms(10); }
    }
    wm_log_info("RES probe done");
}

void oled_probe_dir(int mode)
{
    /* 方向切换测试页：左上/右上/左下/右下画角标，中间写 MODE 数字 */
    char line[8];
    dir_mode = mode;
    oled_hw_init();
    buf_clear();
    draw_str6x8(50, 3, "MODE");
    snprintf(line, sizeof(line), "%d", mode);
    draw_char_big(60, 4, line[0], 2);
    draw_fill_rect(0, 0, 20, 6, 1);          /* 左上角块 */
    draw_fill_rect(108, 0, 20, 6, 1);        /* 右上角块 */
    draw_fill_rect(0, 7, 20, 6, 1);          /* 左下角块 */
    draw_fill_rect(108, 7, 20, 6, 1);        /* 右下角块 */
    oled_flush();
}

void oled_probe_off(void)
{
    cmd(0xAE);   /* display off */
}

/* 杀手锏测试（v19：独立完备序列，不依赖 boot init 是否成功过）：
   电荷泵 + IREF 内部基准 + 全点发光 + 开显。链路一通整屏白亮。 */
void oled_fullon(void)
{
    gpio_rearm();
    wm_log_info("OLED FULLON: cpump+IREF+contrast max+0xA5");
    cmd(0xAE);              /* 先关显示 */
    cmd(0x8D); dat(0x14);   /* 电荷泵 ON（无高压则 0xA5 也不发光） */
    cmd(0xAD); dat(0x30);   /* ★IREF 内部基准（ECBM 秘籍） */
    cmd(0x81); dat(0xFF);   /* contrast 255 */
    cmd(0xA5);              /* entire display ON（无视显存） */
    cmd(0xAF);              /* display on */
}

/* GPIO 回读自检：5 根信号脚写高读回、写低读回，串口打印。
   读回值 != 写入值 = 引脚被其他功能抢占或驱动链异常。 */
void oled_readback(void)
{
    int pins[]  = {PIN_CLK, PIN_MOSI, PIN_RES, PIN_DC, PIN_CS};
    const char *names[] = {"CLK/PB10", "MOSI/PB7", "RES/PB6", "DC/PB11", "CS/PB0"};

    wm_log_info("GPIO readback self-test start");
    for (int i = 0; i < 5; i++) {
        gpio_rearm();
        wm_drv_gpio_data_set((wm_gpio_num_t)pins[i]);
        int hi = wm_drv_gpio_data_get((wm_gpio_num_t)pins[i]);
        wm_drv_gpio_data_reset((wm_gpio_num_t)pins[i]);
        int lo = wm_drv_gpio_data_get((wm_gpio_num_t)pins[i]);
        wm_log_info("  %s: write1 read=%d, write0 read=%d  %s",
                    names[i], hi, lo,
                    (hi == 1 && lo == 0) ? "OK" : "*** MISMATCH ***");
        gp_hi(pins[i]);   /* 恢复高（CS/RES 空闲态） */
    }
    wm_log_info("GPIO readback self-test done");
}

/* ---------- wiretest：PA0-15/PB0-15 全输入+上拉，固件当数字万用表 ----------
   探针一端插屏幕 GND，另一端碰模组排针：碰到与屏幕 GND 连通的脚，该脚读 0。
   MQTT neptune/debug/wiretest 上报 {"pa":"FFFF","pb":"FFFF"}（hex，1=高/悬空，0=接地）。 */
static bool wt_active = false;
static uint32_t wt_pa = 0xFFFFu, wt_pb = 0xFFFFu;

void oled_wiretest_start(void)
{
    for (int i = 0; i < 32; i++) {
        wm_drv_gpio_iomux_func_sel((wm_gpio_num_t)i, WM_GPIO_IOMUX_FUN5);
        wm_drv_gpio_set_dir((wm_gpio_num_t)i, WM_GPIO_DIR_INPUT);
        wm_drv_gpio_set_pullmode((wm_gpio_num_t)i, WM_GPIO_PULL_UP);
    }
    wt_active = true;
    wm_log_info("wiretest ON: PA0-15/PB0-15 input+pullup, probe screen-GND to pins");
}

void oled_wiretest_stop(void)
{
    wt_active = false;
    gpio_rearm();
    wm_log_info("wiretest OFF, OLED pins restored");
}

/* outtest：指定 GPIO 设输出0，其余输入+上拉。
   大哥用母母线桥接被测针 ↔ PB4 针(GPIO20)：wiretest 里 bit4 变 0 = 该针输出真实到达引脚。 */
void oled_outtest_start(int gpio)
{
    for (int i = 0; i < 32; i++) {
        wm_drv_gpio_iomux_func_sel((wm_gpio_num_t)i, WM_GPIO_IOMUX_FUN5);
        wm_drv_gpio_set_dir((wm_gpio_num_t)i, WM_GPIO_DIR_INPUT);
        wm_drv_gpio_set_pullmode((wm_gpio_num_t)i, WM_GPIO_PULL_UP);
    }
    wm_drv_gpio_iomux_func_sel((wm_gpio_num_t)gpio, WM_GPIO_IOMUX_FUN5);
    wm_drv_gpio_set_dir((wm_gpio_num_t)gpio, WM_GPIO_DIR_OUTPUT);
    wm_drv_gpio_data_reset((wm_gpio_num_t)gpio);   /* 输出 0 */
    wt_active = true;
    wm_log_info("outtest ON: GPIO%d output-low, bridge to PB4, watch bit4", gpio);
}

bool oled_wiretest_active(void) { return wt_active; }

/* 有变化时填 out 并返回 true */
bool oled_wiretest_poll(char *out, int outlen)
{
    if (!wt_active) return false;
    uint32_t pa = 0, pb = 0;
    for (int i = 0; i < 16; i++) {
        if (wm_drv_gpio_data_get((wm_gpio_num_t)i) > 0)         pa |= (1u << i);
        if (wm_drv_gpio_data_get((wm_gpio_num_t)(16 + i)) > 0)  pb |= (1u << i);
    }
    if (pa == wt_pa && pb == wt_pb) return false;
    wt_pa = pa; wt_pb = pb;
    snprintf(out, outlen, "{\"pa\":\"%04X\",\"pb\":\"%04X\"}", (unsigned)(pa & 0xFFFF), (unsigned)(pb & 0xFFFF));
    return true;
}

/* regdump：dump GPIOA/GPIOB 全部 8 个寄存器 + PMU 前 16 字。
   用于对比死针（PB0/1/4/5/7=bit0/1/4/5/7）与活针（PB6/10/11=bit6/10/11）的寄存器差异。 */
void oled_regdump(void)
{
    volatile uint32_t *ga = (volatile uint32_t *)0x40011200;   /* WM_GPIOA_BASE_ADDR */
    volatile uint32_t *gb = (volatile uint32_t *)0x40011400;   /* WM_GPIOB_BASE_ADDR */
    volatile uint32_t *pmu = (volatile uint32_t *)0x40010D00;  /* WM_PMU_BASE_ADDR */
    static const char *rn[8] = {"data", "data_en", "dir", "pull_en",
                                "af_sel", "sf_s1", "af_s0", "dn_ena"};
    wm_log_info("REGDUMP GPIOA(0x40011200):");
    for (int r = 0; r < 8; r++)
        wm_log_info("  A.%-7s(0x%02X)=0x%08X", rn[r], r * 4, (unsigned)ga[r]);
    wm_log_info("REGDUMP GPIOB(0x40011400):");
    for (int r = 0; r < 8; r++)
        wm_log_info("  B.%-7s(0x%02X)=0x%08X", rn[r], r * 4, (unsigned)gb[r]);
    wm_log_info("REGDUMP PMU(0x40010D00) first 16 words:");
    for (int r = 0; r < 16; r += 4)
        wm_log_info("  PMU[0x%02X]=%08X %08X %08X %08X", r * 4,
                    (unsigned)pmu[r], (unsigned)pmu[r + 1],
                    (unsigned)pmu[r + 2], (unsigned)pmu[r + 3]);
}

/* ---------- 对外：初始化（复用 lcd_probe.h 接口名） ---------- */
void lcd_probe_init(void)
{
    gpio_init();
    oled_hw_init();
    buf_clear();
    oled_fullon();   /* v19：开机自动全亮自证通信（大哥一眼看到亮=通） */
    delay_ms(2000);  /* 保持全亮 2 秒 */
    cmd(0xA4);       /* 恢复 RAM 显示，进入正常状态页流程 */
}

void lcd_probe_show(int mode)
{
    switch (mode) {
        case LCD_IC_OFF:  oled_probe_off(); break;
        case 4: oled_probe_dir(0); break;   /* 方向测试 0-3 */
        case 5: oled_probe_dir(1); break;
        case 6: oled_probe_dir(2); break;
        case 7: oled_probe_dir(3); break;
        case 9: oled_probe_res(); break;   /* RES 脉冲探针 */
        case 12: oled_fullon(); break;     /* 0xA5 全亮杀手锏 */
        case 13: oled_readback(); break;   /* GPIO 回读自检 */
        default: oled_hw_init(); buf_clear(); oled_flush(); break;
    }
}
