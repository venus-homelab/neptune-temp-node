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
#define PIN_MOSI WM_GPIO_NUM_23   /* PB7  D1/SDIN（右排 PB7 针，真身已实测=GPIO23） */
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

static void spi_slow(void) { volatile int i = 300; while (i--); }
static void spi_byte(uint8_t b)
{
    for (int i = 7; i >= 0; i--) {
        if (b & (1 << i)) gp_hi(PIN_MOSI); else gp_lo(PIN_MOSI);
        gp_lo(PIN_CLK);          /* 下降沿：屏采样 SDIN（ECBM 时序） */
        spi_slow();
        gp_hi(PIN_CLK);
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
        wm_drv_gpio_set_dir((wm_gpio_num_t)pins[i], WM_GPIO_DIR_OUTPUT);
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
        wm_drv_gpio_set_dir((wm_gpio_num_t)pins[i], WM_GPIO_DIR_OUTPUT);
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





/* 有变化时填 out 并返回 true */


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
        case LCD_IC_OFF:  cmd(0xAE); break;   /* 关屏 */
        default:          oled_hw_init(); buf_clear(); oled_flush(); break;  /* on=重初始化+状态页 */
    }
}
