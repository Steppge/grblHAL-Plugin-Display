#pragma once

#include <stdint.h>

// Dimming of the CNC/laser screen after some minutes without a job, with the big clock, the date and the
// battery (CLOCK 1 and the time known), on the top layer. The first touch, turn or press only wakes.

void idle_begin (void);                 // the stored time, before ui_init()
void idle_ui (void);                    // the dim layer, after the screens
void idle_poll (void);                  // from loop()
bool idle_activity (void);              // knob used: counts as use, wakes; true if it was dimmed
bool idle_dimmed (void);                // dimmed: the next touch only wakes
uint8_t idle_minutes (void);            // 0 = never
void idle_set_minutes (uint8_t minutes); // stored
