// Dimming of the CNC/laser screen with the big clock, see idle.h

#include <Arduino.h>
#include <Preferences.h>
#include <lvgl.h>
#include "display_config.h"
#include "display.h"
#include "battery.h"
#include "link.h"
#include "wlan.h"
#include "idle.h"

LV_FONT_DECLARE(font_clock_120)

#define DIM_BRI_PCT     10      // backlight while dimmed
#define COL_TEXT        0xEBEBF0
#define COL_DIM         0x82879A
#define COL_FULL        0x2CF086    // battery really full (the green of the CNC theme)

static Preferences prefs;
static uint8_t minutes = 0;
static bool dimmed = false, wake_hold = false;
static uint32_t knob_ms = 0;
static lv_obj_t *wake_obj, *clock_lbl, *date_lbl, *batt_lbl;
static int clock_min = -1;

static lv_obj_t *text (lv_obj_t *parent, const lv_font_t *font, uint32_t col)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
    lv_label_set_text(l, "");
    lv_obj_add_flag(l, LV_OBJ_FLAG_HIDDEN);
    return l;
}

static void wake_up (void)
{
    if(!dimmed)
        return;
    dimmed = false;
    trace("wake");
    lv_obj_add_flag(clock_lbl, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(date_lbl, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(batt_lbl, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_bg_opa(wake_obj, LV_OPA_TRANSP, 0);
    if(!wake_hold)
        lv_obj_add_flag(wake_obj, LV_OBJ_FLAG_HIDDEN);
    display_backlight(100);
}

static void draw_clock (void)
{
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    if(t.tm_min == clock_min)
        return;
    clock_min = t.tm_min;
    static const char *days[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    lv_label_set_text_fmt(clock_lbl, "%02d:%02d", t.tm_hour, t.tm_min);
    lv_label_set_text_fmt(date_lbl, "%s  %02d.%02d.%04d", days[t.tm_wday], t.tm_mday, t.tm_mon + 1, t.tm_year + 1900);

    // battery at the place of the status bar one, grey; green from BATT_GREEN_V on (really full)
    if(!battery_present()) {
        lv_label_set_text(batt_lbl, "");
        return;
    }
    int p = battery_percent();
    const char *sym = p >= 90 ? LV_SYMBOL_BATTERY_FULL : p >= 60 ? LV_SYMBOL_BATTERY_3 : p >= 35 ? LV_SYMBOL_BATTERY_2
                    : p >= 10 ? LV_SYMBOL_BATTERY_1 : LV_SYMBOL_BATTERY_EMPTY;
    int m = battery_minutes();
    int mv = (int)(battery_volts() * 1000.0f + 0.5f);  // the voltage too, only here on the clock screen
    if(m >= 0)
        lv_label_set_text_fmt(batt_lbl, "%s %d%%  %d,%03dV  %d:%02d", sym, p, mv / 1000, mv % 1000, m / 60, m % 60);
    else
        lv_label_set_text_fmt(batt_lbl, "%s %d%%  %d,%03dV", sym, p, mv / 1000, mv % 1000);
    bool full = battery_volts() >= BATT_GREEN_V;
    lv_obj_set_style_text_color(batt_lbl, lv_color_hex(full ? COL_FULL : COL_DIM), 0);
}

static void dim_down (void)
{
    dimmed = true;
    trace("dim");
    display_backlight(DIM_BRI_PCT);
    bool clock = CLOCK && wifi_time_valid();
    lv_obj_set_style_bg_opa(wake_obj, clock ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_update_flag(clock_lbl, LV_OBJ_FLAG_HIDDEN, !clock);
    lv_obj_update_flag(date_lbl, LV_OBJ_FLAG_HIDDEN, !clock);
    lv_obj_update_flag(batt_lbl, LV_OBJ_FLAG_HIDDEN, !clock);
    clock_min = -1;
    if(clock)
        draw_clock();
    lv_obj_remove_flag(wake_obj, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(wake_obj);
}

// the first touch only wakes: the wake layer takes the whole press and goes away on release
static void wake_event (lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if(code == LV_EVENT_PRESSED) {
        wake_hold = true;
        wake_up();
    } else if(code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        wake_hold = false;
        if(!dimmed)
            lv_obj_add_flag(wake_obj, LV_OBJ_FLAG_HIDDEN);
    }
}

void idle_begin (void)
{
    prefs.begin("idle", false);
    minutes = prefs.getUChar("min", 0);
}

void idle_ui (void)
{
    // on the top layer over everything, black with the clock or see-through; takes the waking touch
    wake_obj = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(wake_obj);
    lv_obj_set_size(wake_obj, lv_display_get_horizontal_resolution(NULL), lv_display_get_vertical_resolution(NULL));
    lv_obj_remove_flag(wake_obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(wake_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(wake_obj, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(wake_obj, LV_OPA_TRANSP, 0);
    lv_obj_add_event_cb(wake_obj, wake_event, LV_EVENT_ALL, NULL);
    // 120 px font of its own (digits and ':' only, tools/clockfont.py): a zoomed 48 px font was computed in
    // software on every redraw and loaded the PSRAM, which caused video underruns
    clock_lbl = text(wake_obj, &font_clock_120, COL_TEXT);
    lv_obj_align(clock_lbl, LV_ALIGN_CENTER, 0, -50);
    date_lbl = text(wake_obj, &lv_font_montserrat_32, COL_DIM);
    lv_obj_align(date_lbl, LV_ALIGN_CENTER, 0, 110);
    batt_lbl = text(wake_obj, &lv_font_montserrat_18, COL_DIM);
    lv_obj_set_pos(batt_lbl, BATT_X, BATT_Y);                  // like the battery in the status bar
    lv_obj_add_flag(wake_obj, LV_OBJ_FLAG_HIDDEN);
}

// after the set time, only while no job runs; a change of the machine state or of the connection wakes it
// and counts as use
void idle_poll (void)
{
    static uint32_t last_state = 0xFFFFFFFF;
    static bool last_online = false;
    if(!wake_obj)
        return;

    uint32_t ms = (uint32_t)minutes * 60000UL;
    if(mc.state != last_state || mc.online != last_online) {
        last_state = mc.state;
        last_online = mc.online;
        lv_display_trigger_activity(NULL);
        wake_up();
    }
    bool quiet = !mc.online || mc.state == STATE_IDLE || (mc.state & (STATE_ALARM | STATE_ESTOP));
    if(!quiet || battery_logging())     // discharge log: the same load all the time
        ms = 0;
    if(!ms) {
        wake_up();
        return;
    }
    uint32_t idle = min(lv_display_get_inactive_time(NULL), millis() - knob_ms);
    if(!dimmed && !wake_hold && idle >= ms)
        dim_down();
    else if(dimmed && !lv_obj_has_flag(clock_lbl, LV_OBJ_FLAG_HIDDEN))
        draw_clock();
}

bool idle_activity (void)
{
    bool was = dimmed;
    knob_ms = millis();
    wake_up();
    return was;
}

bool idle_dimmed (void)
{
    return dimmed;
}

uint8_t idle_minutes (void)
{
    return minutes;
}

void idle_set_minutes (uint8_t m)
{
    minutes = m;
    trace("flash idle");
    prefs.putUChar("min", m);
    lv_display_trigger_activity(NULL);
}
