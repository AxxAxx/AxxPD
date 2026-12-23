/* Host-simulation stub of lcd.h: same API, draws into a RAM framebuffer. */
#ifndef SIM_LCD_H
#define SIM_LCD_H
#include "ugui.h"
#include "main.h"
#define color565(r, g, b) ((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | (((b) & 0xF8) >> 3))
#define RGB(r, g, b) color565(r, g, b)
int8_t LCD_Fill(uint16_t xSta, uint16_t ySta, uint16_t xEnd, uint16_t yEnd, uint16_t color);
void LCD_DrawImage(uint16_t x, uint16_t y, UG_BMP *b);
void LCD_PutChar(uint16_t x, uint16_t y, char ch, UG_FONT* font, uint16_t color, uint16_t bgcolor);
void LCD_PutStr(uint16_t x, uint16_t y,  char *str, UG_FONT* font, uint16_t color, uint16_t bgcolor);
#endif
