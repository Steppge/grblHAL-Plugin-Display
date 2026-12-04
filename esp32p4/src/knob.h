#pragma once

// EC11 encoder on J7 (display_config.h ENCODER): turning = feed override 1 % per detent, 10 % while pressed;
// short press = touch lock on/off; held 1.5 s = feed override back to 100 %. While dimmed it only wakes.

void knob_begin (void);
void knob_poll (void);                  // from loop()
