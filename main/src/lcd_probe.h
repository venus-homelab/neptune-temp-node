#ifndef _LCD_PROBE_H_
#define _LCD_PROBE_H_

#include <stdbool.h>

#define LCD_IC_OFF      0

void lcd_probe_init(void);
void lcd_probe_show(int mode);
void oled_show_status(float temp_c, bool led_on);
void oled_fullon(void);

#endif
