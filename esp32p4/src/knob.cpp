// Rotary encoder: feed override and touch lock, see knob.h

#include <Arduino.h>
#include <driver/gpio.h>
#include "display_config.h"
#include "link.h"
#include "beep.h"
#include "ui.h"
#include "idle.h"
#include "knob.h"

#define KNOB_LONG_MS    1500
#define ENC_SEND_MS       25

static volatile int32_t enc_count = 0;
static volatile uint8_t enc_state = 0;

static void IRAM_ATTR enc_isr (void)
{
    // Gray code: old and new state of A/B -> -1, 0 or +1 (invalid jumps do not count)
    static const int8_t step[16] = { 0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0 };
    uint8_t ab = (gpio_get_level((gpio_num_t)PIN_ENC_A) << 1) | gpio_get_level((gpio_num_t)PIN_ENC_B);
    enc_state = ((enc_state << 2) | ab) & 0x0F;
    enc_count += step[enc_state];
}

void knob_begin (void)
{
    if(!ENCODER)
        return;
    pinMode(PIN_ENC_A, INPUT_PULLUP);
    pinMode(PIN_ENC_B, INPUT_PULLUP);
    pinMode(PIN_ENC_SW, INPUT_PULLUP);
    enc_state = (digitalRead(PIN_ENC_A) << 1) | digitalRead(PIN_ENC_B);
    attachInterrupt(digitalPinToInterrupt(PIN_ENC_A), enc_isr, CHANGE);
    attachInterrupt(digitalPinToInterrupt(PIN_ENC_B), enc_isr, CHANGE);
}

void knob_poll (void)
{
    static bool sw_raw = false, sw_down = false, sw_done = false;
    static uint32_t sw_change = 0, sw_since = 0, last_send = 0;
    if(!ENCODER)
        return;
    uint32_t now = millis();

    // push button, debounced 20 ms
    bool raw = digitalRead(PIN_ENC_SW) == LOW;
    if(raw != sw_raw) {
        sw_raw = raw;
        sw_change = now;
    }
    if(now - sw_change >= 20) {
        if(raw && !sw_down) {
            sw_down = true;
            sw_since = now;
            sw_done = idle_activity();              // waking press: its release does nothing
        } else if(!raw && sw_down) {
            sw_down = false;
            if(!sw_done && now - sw_since < KNOB_LONG_MS)
                ui_touch_lock_toggle();             // short press: touch lock on/off
        } else if(sw_down && !sw_done && now - sw_since >= KNOB_LONG_MS) {
            sw_done = true;                         // the release does nothing
            link_rt(CMD_OVR_FEED_RESET);            // held 1.5 s: feed override back to 100 %
            beep(1, 60, 0);
        }
    }

    // turns, sent together every ENC_SEND_MS; a started detent stays
    if(now - last_send < ENC_SEND_MS)
        return;
    noInterrupts();
    int32_t detents = enc_count / ENC_STEPS;
    enc_count -= detents * ENC_STEPS;
    interrupts();
    if(detents == 0)
        return;
    last_send = now;
    if(idle_activity())         // the first turn only wakes
        return;
    if(ENC_REVERSE)
        detents = -detents;
    if(sw_down)
        sw_done = true;         // turned while pressed: the release is not a press
    // 1 % per detent, 10 % while pressed (grblHAL limits it to 10..200 %)
    uint8_t cmd = sw_down ? (detents > 0 ? CMD_OVR_FEED_PLUS : CMD_OVR_FEED_MINUS)
                          : (detents > 0 ? CMD_OVR_FEED_FINE_PLUS : CMD_OVR_FEED_FINE_MINUS);
    for(int i = abs((int)detents); i > 0; i--)
        link_rt(cmd);
}
