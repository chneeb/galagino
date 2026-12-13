#ifndef _I2C_PAD_H_
#define _I2C_PAD_H_

#include <stdbool.h>

#include "hardware/i2c.h"

// NES Classic Mini controller (Wii extension protocol) over I2C, 3.3 V

void i2c_pad_init(i2c_inst_t *i2c, unsigned sda, unsigned scl);

// call once per frame: collects the reading requested one frame ago and
// requests the next, so no time is spent waiting on the controller
void i2c_pad_poll(void);

// held buttons as BUTTON_* bits from emulation.h. Select+Start together
// give BUTTON_EXTRA (back to the menu) instead of coin and start.
unsigned char i2c_pad_buttons(void);

// whether the controller answered the last poll
bool i2c_pad_connected(void);

// the last 8-byte report, for diagnostics
const unsigned char *i2c_pad_raw(void);

#endif // _I2C_PAD_H_
