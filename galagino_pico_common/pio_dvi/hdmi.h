/*
 * hdmi.h - HDMI data islands for pio_dvi.c's scan-out: audio at 44.1 kHz
 * and the InfoFrames, for any of pio_dvi's modes (the pixel clock is set
 * at run time)
 */
#ifndef _PIO_DVI_HDMI_H_
#define _PIO_DVI_HDMI_H_

#include <stdbool.h>
#include <stdint.h>

#define HDMI_AUDIO_RATE   44100
#define HDMI_ISLAND_WORDS 36   // 2 guard, 32 packet pixels, 2 guard (lanes in bits 0-9, 10-19, 20-29)

#ifdef __cplusplus
extern "C" {
#endif

// before the display starts: the mode's pixel clock, pixels per line,
// CEA-861 VIC (0: none) and the Audio Clock Regeneration N (CTS =
// pix_hz * acr_n / (128 * 44100) must be whole)
void hdmi_init(uint32_t pix_hz, uint32_t h_total, uint8_t vic, uint32_t acr_n);
int hdmi_due(uint32_t line, bool send);    // scan-out interrupt, once per line: its packet, or -1
void hdmi_island(int due, uint32_t *out);  // core 1, packet interrupt: that packet into out

// core 0: mono samples at HDMI_AUDIO_RATE, sent on both channels
uint32_t hdmi_audio_space(void);
void hdmi_audio_write(const int16_t *samples, uint32_t n);
extern volatile uint32_t hdmi_audio_dry;   // output samples the ring had none for

#ifdef __cplusplus
}
#endif

#endif // _PIO_DVI_HDMI_H_
