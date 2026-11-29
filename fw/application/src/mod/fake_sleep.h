#ifndef FAKE_SLEEP_H
#define FAKE_SLEEP_H

#include <stdint.h>

#define FAKE_SLEEP_LEVEL_MAX 3

/* "Sleep Level" setting: alternative to System OFF for boards whose power
 * circuit cuts the supply when the load gets too low (the device reboots by
 * itself a few seconds after going to sleep).
 *
 * Instead of System OFF, the device stays in System ON with the screen off and
 * waits for a button press or an NFC field, then resets (same as a normal
 * wake-up from System OFF).
 *   Level 1: CPU idle, wakes only on button/NFC (lowest consumption)
 *   Level 2: level 1 + HFXO kept running + 1 s safety tick (~0.3-0.5 mA)
 *   Level 3: CPU busy-waits + HFXO (~4-8 mA)
 * Does not return. */
void fake_sleep_run(uint8_t level);

#endif
