/*
 * lcd.h - 640x480p60 DVI/HDMI over HSTX, no frame buffer (lcd.c)
 */
#ifndef _LCD_H_
#define _LCD_H_

#include <stdint.h>

#define LCD_LINES       480
#define LCD_LINE_WORDS  320   // 640 pixels, two per word (low half first), RGB555

#ifdef __cplusplus
extern "C" {
#endif

// Starts the HSTX stream (and the HDMI packets) on core 1. Call before USB
// starts: at a clk_sys that is a multiple of 48 MHz it moves USB to the
// system PLL and takes the USB PLL for HSTX.
void lcd_init(void);

// Where the picture comes from. fill writes output line y (0-479) as
// LCD_LINE_WORDS words; frame runs before line 0 of every display frame.
// Both are called on core 1 just before the line is sent and must run
// from RAM (no flash code or data: core 0 thrashes the XIP cache).
void lcd_set_lines(void (*fill)(int y, uint32_t *words), void (*frame)(void));

// display frames sent so far (counts up at the start of vertical blanking)
uint32_t lcd_frame(void);
// times the stream had to be restarted (an interrupt came too late)
uint32_t lcd_restarts(void);
// lines that were sent before core 1 had filled them
uint32_t lcd_late_lines(void);
// HDMI packets that missed their line
uint32_t lcd_missed_packets(void);

#ifdef __cplusplus
}
#endif

#endif // _LCD_H_
