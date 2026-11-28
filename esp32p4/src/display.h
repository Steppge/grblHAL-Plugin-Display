#pragma once

#include <lvgl.h>

#define LCD_W   1024
#define LCD_H    600

lv_display_t *display_begin (void);     // panel, backlight and the LVGL display, NULL on failure
void display_backlight (uint8_t pct);
bool display_resync (void);             // restarts the video output (picture shifted sideways), from loop() only
void display_boot_info (void);          // once at the start: reason of the start, counters kept over restarts
void display_poll (void);               // from loop(): automatic resync after an underrun
void display_report (void);             // console: underruns, resyncs, buffers, the trace before the last start

// Trace kept over a restart (watchdog, crash; not over power-on): the last events with their time, shown by
// "status" after an unexpected start. A repeated text only counts up. Cheap, from any task, nothing to flash.
void trace (const char *fmt, ...);
void trace_beat (int which);            // 0 loop(), 1 usb_link task, 2 LVGL flush: time of the last round
void trace_step (int which, uint8_t step);  // the part of the round it is in now (names in display.cpp)
void trace_report (void);               // console "trace": the trace of this run
