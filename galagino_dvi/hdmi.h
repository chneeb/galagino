/*
 * hdmi.h - HDMI data islands for lcd.c's scan-out (hdmi.c): audio at
 * 44.1 kHz and the packets lcd.c puts in the blanking
 */
#ifndef _HDMI_H_
#define _HDMI_H_

#include <stdbool.h>
#include <stdint.h>

#define HDMI_AUDIO_RATE   44100
#define HDMI_ISLAND_WORDS 36   // 2 guard, 32 packet pixels, 2 guard (HSTX raw words)

#ifdef __cplusplus
extern "C" {
#endif

void hdmi_init(void);                      // before the display starts
int hdmi_due(uint32_t line, bool send);    // scan-out interrupt, once per line: its packet, or -1
void hdmi_island(int due, uint32_t *out);  // core 1, low-priority interrupt: that packet into out

// core 0: mono samples at HDMI_AUDIO_RATE, sent on both channels
uint32_t hdmi_audio_space(void);
void hdmi_audio_write(const int16_t *samples, uint32_t n);
extern volatile uint32_t hdmi_audio_dry;   // output samples the ring had none for

#ifdef __cplusplus
}
#endif

#endif // _HDMI_H_
