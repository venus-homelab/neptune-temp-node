#ifndef _LCD_PROBE_H_
#define _LCD_PROBE_H_

#include <stdbool.h>

#define LCD_IC_OFF      0
/* 内部约定：4-7=方向测试，9=RES探针，10/11=清屏(旧)，12=全亮0xA5，13=GPIO回读 */

void lcd_probe_init(void);
void lcd_probe_show(int mode);
void oled_show_status(float temp_c, bool led_on);
void oled_probe_dir(int mode);
void lcd_allon(void);
void lcd_alloff(void);
void oled_fullon(void);
void oled_readback(void);
void oled_wiretest_start(void);
void oled_wiretest_stop(void);
bool oled_wiretest_active(void);
bool oled_wiretest_poll(char *out, int outlen);
void oled_outtest_start(int gpio);
void oled_regdump(void);

#endif
