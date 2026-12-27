// User interface (LVGL) for the CrowPanel Advanced 9" (1024x600), style B3 "Electric".
// Same screens and rules as the ESP32-S3 / TS35 display (esp32s3/src/ui.cpp), layout "variant A":
// main screen with the map left, the position top right, below it a jog cross when idle or the
// overrides with the progress during a job, and a fixed row of seven buttons.
//
// Screens: main, zoom (map fullscreen with STOP), menu, move, probe, laser, SD card, settings,
// gamepad buttons and WiFi.
// Buttons fire on tap, on press (HOLD, reacts at once) or after being held (machine moves,
// offsets, abort), a bar inside the button shows the hold time.

#include <Arduino.h>
#include <Preferences.h>
#include <time.h>
#include <lvgl.h>
#include "ui.h"
#include "link.h"
#include "map.h"
#include "theme.h"
#include "beep.h"
#include "wlan.h"
#include "display.h"
#include "usb_link.h"
#include "idle.h"
#include "app_slots.h"
#include "battery.h"
#include "touch.h"

#define LONG_PRESS_MS       600     // buttons that move the machine or change offsets
#define FORCE_UNLOCK_MS    3000     // unlock without homing ($22 override locks)
#define MAP_REDRAW_MS       300
#define MAP_TAG_MAIN        0       // map_render_start() tags
#define MAP_TAG_ZOOM        1
#define PROBE_MAX_DIST     50.0f    // max. probing distance (mm), limited further by the work envelope
#define PROBE_RETRACT       5.0f
#define JOG_FEED          3000      // mm/min, grblHAL limits it to the axis max. rate

#define SCR_W   LCD_W
#define SCR_H   LCD_H
#define CARD_Y    64    // below the status bar
#define MAP_W    556    // map card
#define MAP_H    420
#define SIDE_X   580    // position card and jog / override card
#define SIDE_W   432
#define DRO_H    174    // position card (tap: Go to)
#define ACT_Y    248    // jog / override card (tap: Move)
#define ACT_H    236
#define ROW_Y    496    // fixed button row
#define ROW_H     92
#define ROW_N      8

enum action_t {
    A_None = -1,
    A_Menu, A_Back, A_Home, A_Unlock, A_Reset, A_ForceUnlock, A_ZeroX, A_ZeroY, A_ZeroZ,
    A_Hold, A_Resume, A_Load, A_Start, A_FeedDn, A_FeedUp, A_FeedReset, A_PwrDn, A_PwrUp, A_PwrReset,
    A_Zoom, A_ZoomBack, A_ZoomStop, A_View, A_CornerGo,
    A_ScrMove, A_ScrProbe, A_ScrLaser, A_ScrSd,
    A_JogXm, A_JogXp, A_JogYm, A_JogYp, A_JogZm, A_JogZp,
    A_Step0, A_Step1, A_Step2, A_Step3, A_Step4,
    A_PlateDn, A_PlateUp, A_PFeedDn, A_PFeedUp, A_Probe,
    A_LPwrDn, A_LPwrUp, A_LTimeDn, A_LTimeUp, A_Fire,
    A_SdRefresh, A_SdRun, A_SdPick, A_SdDel, A_SdDelAsk, A_SdDelYes, A_SdDelNo,
    A_ScrSettings, A_Key, A_KeyDel, A_KeyClr, A_KeyNow, A_Save, A_JobReset,
    A_ScrWifi, A_WifiToggle, A_WifiSave, A_WifiScan, A_WebMode, A_FwOk, A_FwCancel,
    A_GpChange, A_GpCancel, A_GpDefaults, A_GpPair, A_GpForget, A_Mode,
    A_ScrGoto, A_GField, A_GKey, A_GDel, A_GClr, A_GOrder, A_GMach, A_GGo,
    A_ToolDn, A_ToolUp, A_ToolXDir, A_ToolYDir, A_ToolOn, A_XY0Mode, A_XY0Go,
    A_MachMode, A_StartYes, A_StartNo
};

enum screen_t { S_Main, S_Zoom, S_Menu, S_Move, S_Probe, S_Laser, S_Sd, S_SetGroups, S_SetList, S_SetEdit, S_Gamepad, S_Wifi,
                S_Goto, S_Count };

struct ui_btn_t {
    lv_obj_t *obj, *icon, *text, *bar;
    int tap, hold;          // actions
    uint16_t hold_ms;
    bool tap_on_press;
    bool repeat;            // held: the tap action again and again, faster after a while (arg: step multiplier)
    uint32_t next;          // time of the next repeat
    bool fired;
    uint32_t t0;
    uint32_t c1, c2;        // gradient colors, both 0 = glass
    int arg;
};

static const float step_val[] = { 0.01f, 0.05f, 0.1f, 1.0f, 10.0f };
static const uint32_t ax_col[3] = { COL_X, COL_Y, COL_Z };      // axis badges
static const uint8_t laser_pwr_val[] = { 1, 2, 3, 5, 10, 15, 20, 25, 30, 40, 50, 60, 70, 80, 90, 100 };
static const uint16_t laser_time_val[] = { 10, 20, 50, 100, 200, 500, 1000, 2000 };
static const uint16_t probe_feed_val[] = { 25, 50, 100, 150, 200, 300 };
#define N_VAL(a) (int)(sizeof(a) / sizeof(a[0]))

static Preferences prefs;
static struct {
    float plate;
    uint8_t probe_feed, laser_pwr, laser_time, step;
} cfg = { 0.0f, 2, 4, 3, 3 };

static ui_btn_t btns[200];
static int n_btns = 0;
static screen_t screen = S_Main;
static lv_obj_t *scr_obj[S_Count];

// top bar
static ui_btn_t *b_menu, *b_mode;
static lv_obj_t *pill, *pill_lbl, *lbl_feed, *lbl_pwr, *lbl_wcs, *lbl_link, *lbl_clock, *lbl_bt, *lbl_batt, *lbl_lock;
static bool touch_locked = false;       // short knob press in the CNC mode, not stored

// main
static lv_obj_t *map_card, *map_canvas, *map_name, *map_hint, *dro_card, *dro_val[3], *dro_mach[3];
static lv_obj_t *prog_track, *prog_fill, *lbl_pct, *lbl_sub, *tool_h, *tool_v, *tool_c;
static ui_btn_t *row[ROW_N], *b_zoom, *b_view, *b_corner;
// preview corner: tapping the map steps through them, the position card shows it, GO moves there
enum { CORNER_LL, CORNER_LR, CORNER_UR, CORNER_UL, CORNER_MID, CORNERS };
static uint8_t corner_sel = CORNER_LL;
static lv_obj_t *corner_dot, *dro_rname[3][3], *dro_rval[3][3];    // right side: tool, stock, path (Z: top, cut)
#define DRO_RVAL_DX  42     // values right of the names
#define TOOL3D_D         3.0f   // tool diameter in the 3D view without a tool list (mm)
#define DRO_RIGHT_X 180     // left edge of "stock ..." in the position card
#define DRO_W       328     // position card, the cutter card right of it
#define TOOL_X      (SIDE_X + DRO_W + 8)
#define TOOL_W      (SIDE_X + SIDE_W - TOOL_X)
// cutter card: diameter, side of the edge per axis (minus: the work zero is on the + side of the tool,
// e.g. touching the right/back edge with +X to the left), on: X0/Y0 set the axis to -/+ radius
static float tool_d = 6.0f;
static float tool_d_user = 6.0f;        // set by hand: only this one is stored, not the one of each file
static uint8_t tool_neg = 3;            // bit 0: X minus, bit 1: Y minus (stored)
static bool tool_on = false;            // not stored: off after every start
static lv_obj_t *tool_card, *tool_val;
static ui_btn_t *b_tool_dir[2], *b_tool_on;
static ui_btn_t *b_mach_mode;           // jog card: laser or CNC mode ($32), hold to change
static lv_obj_t *start_box, *start_text;    // main screen: START although the content does not fit the file type
static ui_btn_t *b_xy0_mode, *b_xy0_go;  // jog card: X0 Y0 of G54 or of the machine (goto_mach)
static lv_obj_t *jog_box, *ovr_box, *ovr_val[2], *ovr_name_lbl[2];
static ui_btn_t *b_step_main[5];
static int map_ox = 6, map_oy = 6;     // canvas position in the map card
static bool view_preview = false;       // map card shows the G-code preview instead of the machine area
static bool view_3d = false;            // ... as 3D view (CNC files with a depth map, PREVIEW_3D)
static uint16_t preview_seen = 0;
static uint16_t *map_buf = NULL, *map_back = NULL;   // shown and rendered in the background (map_render_start())
static int map_w = 0, map_h = 0;
static map_view_t map_v;

// zoom
static lv_obj_t *zoom_canvas, *zoom_chip, *zoom_dot, *zoom_lbl, *ztool_h, *ztool_v, *ztool_c, *ztool_ring, *tool_ring;
static ui_btn_t *b_zback, *b_stop;
static uint16_t *zoom_buf = NULL, *zoom_back = NULL;
static map_view_t zoom_v;
static bool stop_req = false;
static uint32_t stop_at = 0;            // time of the STOP tap
#define ABORT_LOCK_MS       700         // STOP turns into ABORT: a second tap right away does not abort the job
static uint32_t hold_done_at = 0;       // the hold came to a stop

static bool abort_ready (void)
{
    return millis() - hold_done_at >= ABORT_LOCK_MS;
}

// move, probe, laser, sd
static lv_obj_t *move_pos, *move_step_lbl;
static ui_btn_t *b_step[N_VAL(step_val)];
static ui_btn_t *b_probe;
static lv_obj_t *probe_plate, *probe_feed, *probe_msg, *laser_pwr, *laser_time, *laser_msg;
static lv_obj_t *sd_list, *sd_msg;

// message banner below the top bar, errors and refused commands
static lv_obj_t *banner, *banner_lbl;
static uint32_t banner_until = 0;       // 0 = until tapped
static bool job_error = false;          // an SD job ended with an error, grblHAL needs a reset
static uint16_t err_seen = 0, refused_seen = 0;

// settings
static lv_obj_t *grp_list, *grp_msg, *set_list, *set_title;
static lv_obj_t *ed_title, *ed_name, *ed_now, *ed_hint, *ed_entry;
static ui_btn_t *b_save, *b_dot, *b_minus;
static char set_group[24] = "";
static int set_cur = -1;                // index into setlist.item
static char edit_buf[24] = "";
static uint16_t setlist_seen = 0;
static bool set_verify = false;         // a changed value is waiting for its confirmation
static uint32_t set_verify_at = 0;
// Z height bar next to the map: machine Z range, Z range of the preview (light yellow), work zero (yellow)
// and the tool (cyan)
struct zbar_t {
    lv_obj_t *track, *band, *zero, *mark;
    int h;
};
static zbar_t zbar_main, zbar_zoom;

// gamepad button assignment (gamepad plugin settings $450-$457)
static const char *const gp_fn_name[GP_FUNCTIONS] = { "Feed hold / STOP", "Resume", "Homing", "X0 Y0", "Z0",
                                                      "Unlock / Reset", "Jog step", "Jog enable" };
static const char *const gp_fn_trigger[GP_FUNCTIONS] = { "Tap / hold", "Tap", "Hold", "Hold", "Hold", "Tap", "Tap", "Tap" };
static const char *const gp_key_name[] = { "-", "Cross", "Circle", "Square", "Triangle", "L1", "R1", "L3", "R3",
                                           "PS", "Share", "Options" };
static const uint8_t gp_default_key[GP_FUNCTIONS] = { 2, 1, 4, 3, 6, 9, 10, 11 };    // as gamepad_plugin.c
static lv_obj_t *gp_key_lbl[GP_FUNCTIONS], *gp_change[GP_FUNCTIONS], *gp_learn_box, *gp_learn_lbl, *gp_learn_time, *gp_list;
static ui_btn_t *b_gp_defaults, *b_gp_pair, *b_gp_forget;
static lv_obj_t *gp_state_lbl;
static bool gp_pairing = false, gp_pair_seen = false;    // pairing window requested / reported open
static uint32_t gp_pair_sent = 0;
static int gp_learn_fn = -1;            // function waiting for its new button, -1 = none
static uint32_t gp_learn_until = 0, gp_verify_at = 0;
static uint16_t gp_key_seen = 0;

// Taps on list rows and on buttons inside scrolling lists count only when the finger stayed in
// place and the list did not move: small drags on the resistive touch stay below LVGL's scroll
// limit and were taken as taps.
#define TAP_SLOP            10      // px
static struct { lv_point_t p; uint32_t t; bool ok; } tap;
static uint32_t list_scrolled = 0;      // millis() of the last movement of a list

static void wifi_mask (int i);

static bool move_from_main = false;     // Move was opened from the jog card, back returns to main

// Go to: target per axis (typed ones only, an untouched axis stays where it is), axis order, work or machine
// coordinates; order and coordinate system are kept in the NVS
#define GOTO_ORDERS 7
static const char *const goto_order_name[GOTO_ORDERS] = { "Z  Y  X", "Z  X  Y", "X  Y  Z", "Y  X  Z", "Z  XY", "XY  Z", "XYZ" };
static const char *const goto_order_steps[GOTO_ORDERS][3] = {
    { "Z", "Y", "X" }, { "Z", "X", "Y" }, { "X", "Y", "Z" }, { "Y", "X", "Z" }, { "Z", "XY", NULL }, { "XY", "Z", NULL },
    { "XYZ", NULL, NULL } };
static lv_obj_t *goto_field[3], *goto_val_lbl[3], *goto_msg;
static ui_btn_t *b_goto_order[GOTO_ORDERS], *b_goto_work, *b_goto_mach, *b_goto_go;
static char goto_val[3][16];
static bool goto_set[3], goto_fresh = true;
static int goto_sel = 0;
static uint8_t goto_order = 0;
static bool goto_mach = false;
static int pending_screen = -1;         // screen change requested from a list row event

// WiFi
static lv_obj_t *lbl_wifi, *wifi_status, *wifi_dd, *wifi_ta[4], *wifi_kb, *ota_box, *ota_bar, *ota_lbl;
static lv_obj_t *wifi_form;             // everything but the keyboard, moved up while typing
static bool wifi_scanning = false, wifi_picked = false;  // a network was picked in the list after a scan
static ui_btn_t *b_wifi_toggle, *b_web;
static lv_obj_t *fw_box, *fw_status;    // Settings > Display firmware: update dialog
static lv_obj_t *lost_box, *lost_lbl;   // message in the middle while the controller is not connected
static ui_btn_t *b_fw_ok;
static ui_btn_t *b_sd_run, *b_sd_del;
static char sd_sel[64] = "";
static uint16_t files_seq = 0, msg_seq = 0;
static bool sd_dirty = false;           // the selection changed: recolor the rows (the list is not rebuilt)
// delete mode: taps mark files, "Delete (n)" asks, then $FD=/<file> is sent for each marked file
static lv_obj_t *sd_row[LINK_FILES_MAX], *sd_chk[LINK_FILES_MAX];
static bool sd_mark[LINK_FILES_MAX];
static int sd_rows = 0;                // rows built by sd_fill()
static bool sd_del_mode = false;
static int sd_del_next = -1;            // >= 0: deleting, index of the next marked file to send
static int sd_del_done = 0, sd_del_total = 0;
static lv_obj_t *sd_del_box, *sd_del_text;
static void sd_del_mode_set (bool on);

// state
static bool job_mode = false, unlock_pending = false;
static uint32_t job_run_ms = 0;         // time cutting, without holds
static bool job_joined = false;         // the job ran already when the display came up or reconnected
static int job_pct0 = 0;                // progress when it was first seen (0 for a job seen from its start)
static uint32_t job_t0 = 0, job_secs = 0, last_map = 0, last_state = STATE_IDLE;
static char msg[64] = "";

// two passes: with the set feed, back up, then slowly for the exact height (Z0 is set where the axis stops,
// a bit below the contact: 0.05 mm at 300 mm/min, below 0.001 mm at 25)
#define PROBE_SLOW_FEED     25      // mm/min
#define PROBE_BACK          1.5f    // up between the passes (mm)
#define PROBE_SLOW_DIST     1.0f    // the second pass ends at most this far below the first contact
static enum { P_Off, P_Start, P_Busy, P_Back, P_Done } probe_seq = P_Off;
static bool probe_slow = false;     // second pass
static float probe_z = 0.0f, probe_low = 0.0f;  // first contact and lowest target of the second pass (work Z)
static uint32_t probe_t0;
static uint16_t probe_stops, probe_refused, probe_err;  // counters at the start, a change ends the sequence

// ------------------------------------------------------------------------
// Helpers
// ------------------------------------------------------------------------

static inline lv_color_t C (uint32_t c)
{
    return lv_color_hex(c);
}

static lv_obj_t *box (lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *o = lv_obj_create(parent);

    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);

    return o;
}

static lv_obj_t *glass (lv_obj_t *parent, int x, int y, int w, int h, int r)
{
    lv_obj_t *o = box(parent, x, y, w, h);

    lv_obj_set_style_radius(o, r, 0);
    lv_obj_set_style_bg_color(o, C(COL_CARD), 0);
    lv_obj_set_style_bg_opa(o, OPA_CARD, 0);
    lv_obj_set_style_border_color(o, C(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(o, 40, 0);
    lv_obj_set_style_border_width(o, 1, 0);

    return o;
}

static void gradient (lv_obj_t *o, uint32_t c1, uint32_t c2, lv_grad_dir_t dir)
{
    lv_obj_set_style_bg_color(o, C(c1), 0);
    lv_obj_set_style_bg_grad_color(o, C(c2), 0);
    lv_obj_set_style_bg_grad_dir(o, dir, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
}

static lv_obj_t *label (lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);

    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, C(color), 0);
    lv_label_set_text(l, text);

    return l;
}

static void set_text (lv_obj_t *l, const char *text)
{
    if(strcmp(lv_label_get_text(l), text))
        lv_label_set_text(l, text);
}

// Only a real change: LVGL redraws an object on every remove of HIDDEN, also when it was visible already,
// and ui_update() runs about 10 times a second (that kept large areas redrawing and loaded the PSRAM).
static void show (lv_obj_t *o, bool on)
{
    if(on == !lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN))
        return;
    if(on)
        lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

// Style setters for ui_update(): LVGL redraws on every set, also with the same value
static void text_color (lv_obj_t *o, lv_color_t c)
{
    if(!lv_color_eq(lv_obj_get_style_text_color(o, 0), c))
        lv_obj_set_style_text_color(o, c, 0);
}

static void bg_color (lv_obj_t *o, lv_color_t c)
{
    if(!lv_color_eq(lv_obj_get_style_bg_color(o, 0), c))
        lv_obj_set_style_bg_color(o, c, 0);
}

static void border_color (lv_obj_t *o, lv_color_t c)
{
    if(!lv_color_eq(lv_obj_get_style_border_color(o, 0), c))
        lv_obj_set_style_border_color(o, c, 0);
}

static void bg_opa (lv_obj_t *o, lv_opa_t opa)
{
    if(lv_obj_get_style_bg_opa(o, 0) != opa)
        lv_obj_set_style_bg_opa(o, opa, 0);
}

static void tap_track (lv_event_t *e)
{
    lv_indev_t *indev = lv_indev_active();
    lv_point_t p;

    if(indev == NULL)
        return;
    lv_indev_get_point(indev, &p);

    if(lv_event_get_code(e) == LV_EVENT_PRESSED) {
        tap.p = p;
        tap.t = millis();
        tap.ok = millis() - list_scrolled > 150;    // a tap that stops a moving list selects nothing
    } else if(abs(p.x - tap.p.x) > TAP_SLOP || abs(p.y - tap.p.y) > TAP_SLOP)
        tap.ok = false;
}

// for objects in a scrolling list, the CLICKED handler asks tap_valid()
static void tap_guard (lv_obj_t *o)
{
    lv_obj_add_event_cb(o, tap_track, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(o, tap_track, LV_EVENT_PRESSING, NULL);
}

static bool tap_valid (void)
{
    return tap.ok && (int32_t)(list_scrolled - tap.t) < 0;
}

static void list_track (lv_obj_t *list)
{
    lv_obj_add_event_cb(list, [](lv_event_t *e) { list_scrolled = millis(); }, LV_EVENT_SCROLL, NULL);
}

// ------------------------------------------------------------------------
// Buttons
// ------------------------------------------------------------------------

static void action_run (int action, int arg);

static void btn_event (lv_event_t *e)
{
    ui_btn_t *b = (ui_btn_t *)lv_event_get_user_data(e);

    switch(lv_event_get_code(e)) {

        case LV_EVENT_PRESSED:
            beep_click();
            b->t0 = millis();
            b->next = b->t0 + 400;
            b->fired = false;
            if(b->tap_on_press && b->tap != A_None) {
                b->fired = true;
                action_run(b->tap, b->arg);
            }
            break;

        case LV_EVENT_PRESSING:
            // repeat: first one at once (tap_on_press), from 0.4 s every 70 ms, from 2 s in steps of ten
            if(b->repeat && b->tap != A_None) {
                uint32_t now = millis(), t = now - b->t0;
                if(t >= 400 && (int32_t)(now - b->next) >= 0) {
                    b->next = now + 70;
                    action_run(b->tap, t >= 2000 ? 10 : 1);
                }
                break;
            }
            if(b->hold != A_None && !b->fired) {
                uint32_t t = millis() - b->t0;
                if(t >= b->hold_ms) {
                    b->fired = true;
                    show(b->bar, false);
                    action_run(b->hold, b->arg);
                } else if(t > 120) {
                    show(b->bar, true);
                    lv_obj_set_width(b->bar, (lv_obj_get_style_width(b->obj, 0) - 20) * t / b->hold_ms);
                }
            }
            break;

        case LV_EVENT_RELEASED:
            show(b->bar, false);
            if(!b->fired && !b->tap_on_press && b->tap != A_None)
                action_run(b->tap, b->arg);
            b->fired = true;
            break;

        case LV_EVENT_PRESS_LOST:
            show(b->bar, false);
            b->fired = true;
            break;

        default:
            break;
    }
}

static void btn_colors (ui_btn_t *b, uint32_t c1, uint32_t c2)
{
    b->c1 = c1;
    b->c2 = c2;

    if(c1 || c2) {
        gradient(b->obj, c1, c2, LV_GRAD_DIR_VER);
        lv_obj_set_style_border_width(b->obj, 0, 0);
        lv_obj_set_style_text_color(b->obj, C(COL_TEXT), 0);
    } else {
        lv_obj_set_style_bg_color(b->obj, C(COL_CARD), 0);
        lv_obj_set_style_bg_grad_dir(b->obj, LV_GRAD_DIR_NONE, 0);
        lv_obj_set_style_bg_opa(b->obj, OPA_CARD, 0);
        lv_obj_set_style_border_width(b->obj, 1, 0);
        lv_obj_set_style_text_color(b->obj, C(COL_TEXT), 0);
    }
}

// Icon above the text when the button has both, centered otherwise. Called again when
// btn_set() changes the content (the main row buttons start empty).
static void btn_layout (ui_btn_t *b)
{
    bool two = *lv_label_get_text(b->icon) && *lv_label_get_text(b->text);
    int h = lv_obj_get_style_height(b->obj, 0);

    lv_obj_align(b->icon, LV_ALIGN_CENTER, 0, two ? -h / 6 : 0);
    lv_obj_align(b->text, LV_ALIGN_CENTER, 0, two ? h / 4 : 0);
}

// icon and/or text, the fonts follow the button height
static ui_btn_t *btn (lv_obj_t *parent, int x, int y, int w, int h, int r, const char *icon, const char *text,
                      uint32_t c1, uint32_t c2, int tap, int hold = A_None, uint16_t hold_ms = LONG_PRESS_MS)
{
    // more buttons than btns[] holds: the last one is reused (the screen is wrong, but no memory is overwritten)
    if(n_btns >= N_VAL(btns)) {
        Serial.println("ui: btns[] is full, make it larger");
        n_btns = N_VAL(btns) - 1;
    }
    ui_btn_t *b = &btns[n_btns++];

    b->obj = glass(parent, x, y, w, h, r);
    lv_obj_add_flag(b->obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(b->obj, 2);

    // disabled: plain glass, dimmed text
    lv_obj_set_style_bg_color(b->obj, C(COL_CARD), LV_STATE_DISABLED);
    lv_obj_set_style_bg_grad_dir(b->obj, LV_GRAD_DIR_NONE, LV_STATE_DISABLED);
    lv_obj_set_style_bg_opa(b->obj, 90, LV_STATE_DISABLED);
    lv_obj_set_style_border_width(b->obj, 1, LV_STATE_DISABLED);
    lv_obj_set_style_text_color(b->obj, C(COL_MUTED), LV_STATE_DISABLED);
    lv_obj_set_style_text_opa(b->obj, 150, LV_STATE_DISABLED);
    // pressed: brighter edge
    lv_obj_set_style_border_width(b->obj, 2, LV_STATE_PRESSED);
    lv_obj_set_style_border_opa(b->obj, 200, LV_STATE_PRESSED);

    const lv_font_t *ifont = h >= 90 ? &lv_font_montserrat_32 : (h >= 56 ? &lv_font_montserrat_28 : &lv_font_montserrat_24);

    b->icon = lv_label_create(b->obj);
    lv_obj_set_style_text_font(b->icon, ifont, 0);
    lv_label_set_text(b->icon, icon ? icon : "");

    b->text = lv_label_create(b->obj);
    lv_obj_set_style_text_font(b->text, h >= 90 ? &lv_font_montserrat_20 : &lv_font_montserrat_18, 0);
    lv_label_set_text(b->text, text ? text : "");
    btn_layout(b);

    b->bar = box(b->obj, 10, h - 9, 0, 4);
    lv_obj_set_style_radius(b->bar, 2, 0);
    lv_obj_set_style_bg_color(b->bar, C(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(b->bar, LV_OPA_COVER, 0);
    show(b->bar, false);

    b->tap = tap;
    b->hold = hold;
    b->hold_ms = hold_ms;
    b->tap_on_press = false;
    b->repeat = false;
    b->fired = true;
    b->arg = 0;
    btn_colors(b, c1, c2);

    lv_obj_add_event_cb(b->obj, btn_event, LV_EVENT_ALL, b);

    return b;
}

static void btn_set (ui_btn_t *b, const char *icon, const char *text, uint32_t c1, uint32_t c2,
                     int tap, int hold = A_None, uint16_t hold_ms = LONG_PRESS_MS, bool on_press = false)
{
    bool two = *lv_label_get_text(b->icon) && *lv_label_get_text(b->text);

    set_text(b->icon, icon ? icon : "");
    set_text(b->text, text ? text : "");
    if(two != (*lv_label_get_text(b->icon) && *lv_label_get_text(b->text)))
        btn_layout(b);
    if(c1 != b->c1 || c2 != b->c2)
        btn_colors(b, c1, c2);
    b->tap = tap;
    b->hold = hold;
    b->hold_ms = hold_ms;
    b->tap_on_press = on_press;
}

static void btn_enable (ui_btn_t *b, bool on)
{
    if(on == lv_obj_has_state(b->obj, LV_STATE_DISABLED)) {
        if(on)
            lv_obj_remove_state(b->obj, LV_STATE_DISABLED);
        else
            lv_obj_add_state(b->obj, LV_STATE_DISABLED);
    }
}

// ------------------------------------------------------------------------
// Background
// ------------------------------------------------------------------------

static lv_image_dsc_t bg_dsc;

static void background (void)
{
    uint16_t *px = (uint16_t *)ps_malloc(SCR_W * SCR_H * 2);

    if(px == NULL) {
        lv_obj_set_style_bg_color(lv_screen_active(), C(COL_BG1), 0);
        return;
    }

    // vertical gradient with two soft color blobs, as in the mockups
    struct { float x, y, r; uint32_t c; } blob[2] = { { 150, 570, 500, COL_BLOB1 }, { 900, 0, 500, COL_BLOB2 } };

    for(int y = 0; y < SCR_H; y++) {
        float t = (float)y / SCR_H, r = 0, g = 0, b = 0;
        r = ((COL_BG1 >> 16) & 0xFF) * (1 - t) + ((COL_BG2 >> 16) & 0xFF) * t;
        g = ((COL_BG1 >> 8) & 0xFF) * (1 - t) + ((COL_BG2 >> 8) & 0xFF) * t;
        b = (COL_BG1 & 0xFF) * (1 - t) + (COL_BG2 & 0xFF) * t;
        for(int x = 0; x < SCR_W; x++) {
            float pr = r, pg = g, pb = b;
            for(auto &bl : blob) {
                float dx = x - bl.x, dy = y - bl.y, d2 = (dx * dx + dy * dy) / (bl.r * bl.r);
                float a = 0.90f * expf(-d2 * 1.6f);
                pr += (((bl.c >> 16) & 0xFF) - pr) * a;
                pg += (((bl.c >> 8) & 0xFF) - pg) * a;
                pb += ((bl.c & 0xFF) - pb) * a;
            }
            px[y * SCR_W + x] = (((int)pr & 0xF8) << 8) | (((int)pg & 0xFC) << 3) | ((int)pb >> 3);
        }
    }

    memset(&bg_dsc, 0, sizeof(bg_dsc));
    bg_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    bg_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    bg_dsc.header.w = SCR_W;
    bg_dsc.header.h = SCR_H;
    bg_dsc.header.stride = SCR_W * 2;
    bg_dsc.data_size = SCR_W * SCR_H * 2;
    bg_dsc.data = (const uint8_t *)px;

    lv_obj_t *img = lv_image_create(lv_screen_active());
    lv_image_set_src(img, &bg_dsc);
    lv_obj_set_pos(img, 0, 0);
}

// ------------------------------------------------------------------------
// Message banner
// ------------------------------------------------------------------------

static void banner_show (const char *text, uint32_t color, uint32_t ms)
{
    lv_label_set_text(banner_lbl, text);
    lv_obj_set_style_bg_color(banner, C(color), 0);
    show(banner, true);
    banner_until = ms ? millis() + ms : 0;
}

static void banner_hide (void)
{
    show(banner, false);
}

static const char *error_text (uint16_t code)
{
    switch(code) {
        case 1:  return "Expected command letter";
        case 2:  return "Bad number format";
        case 3:  return "Invalid $ statement";
        case 9:  return "Locked (alarm or job)";
        case 10: return "Soft limit";
        case 15: return "Jog beyond travel";
        case 16: return "Invalid jog command";
        case 20: return "Unsupported G-code";
        case 22: return "Feed rate missing";
        case 33: return "Invalid target";
        case 45: return "Limit switch engaged";
        case 46: return "Homing required";
        case 52: return "Setting value out of range";
        case 60: case 64: case 65: return "SD card not mounted";
        case 61: return "File read error";
        case 71: case 72: case 73: case 74: case 75: case 76: return "Expression error";
        default: return "";
    }
}

// Firmware update over the home network (wifi_cfg): OK switches there and waits for the firmware
// (PlatformIO OTA or the upload page), Cancel goes back to the machine network.
static void build_fw (lv_obj_t *root)
{
    char buf[64];

    fw_box = box(root, 0, 0, SCR_W, SCR_H);
    lv_obj_set_style_bg_color(fw_box, C(COL_BG2), 0);
    lv_obj_set_style_bg_opa(fw_box, 235, 0);
    lv_obj_add_flag(fw_box, LV_OBJ_FLAG_CLICKABLE);     // nothing below reacts meanwhile

    lv_obj_t *card = glass(fw_box, 212, 110, 600, 380, 18);
    lv_obj_t *l = label(card, &lv_font_montserrat_32, COL_TEXT, "Update");
    lv_obj_set_pos(l, 28, 24);
    snprintf(buf, sizeof(buf), "Display firmware %s, built %s %s", DISPLAY_VERSION, __DATE__, __TIME__);
    l = label(card, &lv_font_montserrat_20, COL_MUTED, buf);
    lv_obj_set_pos(l, 28, 82);
    fw_status = label(card, &lv_font_montserrat_24, COL_TEXT, "");
    lv_label_set_long_mode(fw_status, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(fw_status, 544);
    lv_obj_set_pos(fw_status, 28, 130);

    b_fw_ok = btn(card, 28, 280, 260, 72, 16, LV_SYMBOL_OK, "OK", COL_GREEN1, COL_GREEN2, A_FwOk);
    btn(card, 312, 280, 260, 72, 16, LV_SYMBOL_CLOSE, "Cancel", 0, 0, A_FwCancel);
    show(fw_box, false);
}

static void update_fw (void)
{
    char buf[192];
    bool idle = !mc.online || mc.state == STATE_IDLE || (mc.state & (STATE_ALARM | STATE_ESTOP));

    if(!wifi_update_mode_on()) {
        if(!*wifi_cfg.ssid)
            strcpy(buf, "No home network set: enter it on the WiFi screen first.");
        else if(!idle)
            strcpy(buf, "Not while the machine is running.");
        else
            snprintf(buf, sizeof(buf), "OK connects to '%s' and waits for the new firmware.", wifi_cfg.ssid);
        strlcat(buf, "\nOr: firmware.bin on the display's SD card, then switch off and on.", sizeof(buf));
        show(b_fw_ok->obj, true);
        btn_enable(b_fw_ok, idle && *wifi_cfg.ssid);
    } else {
        if(wifi_state() == Wifi_Connected)
            snprintf(buf, sizeof(buf), "Waiting for firmware\n%s.local   %s", wifi_host(), wifi_ip());
        else
            snprintf(buf, sizeof(buf), "Connecting to '%s'...  %s", wifi_cfg.ssid, wifi_fail_text());
        show(b_fw_ok->obj, false);
    }
    set_text(fw_status, buf);
}

static void build_banner (lv_obj_t *root)
{
    banner = box(root, 12, CARD_Y, SCR_W - 24, 56);
    lv_obj_set_style_radius(banner, 12, 0);
    lv_obj_set_style_bg_opa(banner, 235, 0);
    lv_obj_add_flag(banner, LV_OBJ_FLAG_CLICKABLE);
    banner_lbl = label(banner, &lv_font_montserrat_18, COL_TEXT, "");
    lv_label_set_long_mode(banner_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(banner_lbl, SCR_W - 60);
    lv_obj_center(banner_lbl);
    lv_obj_add_event_cb(banner, [](lv_event_t *e) { banner_hide(); }, LV_EVENT_CLICKED, NULL);
    show(banner, false);
}

// ------------------------------------------------------------------------
// Screens
// ------------------------------------------------------------------------

static void screen_show (screen_t s)
{
    screen = s;
    for(int i = 0; i < S_Count; i++)
        show(scr_obj[i], i == s);

    // top bar everywhere but in the zoom view, menu button goes back on sub-screens
    bool top = s != S_Zoom;
    show(b_menu->obj, top);
    show(pill, top);
    show(lbl_feed, top);
    show(lbl_pwr, top);
    show(lbl_wcs, top);
    show(lbl_link, top);
    show(lbl_wifi, top);
    show(lbl_clock, top);
    show(lbl_bt, top);
    show(lbl_lock, top);
    show(lbl_batt, top);
    show(b_mode->obj, top && app_other_deck());
    if(s == S_Main)
        btn_set(b_menu, LV_SYMBOL_LIST, NULL, 0, 0, A_Menu);
    else
        btn_set(b_menu, LV_SYMBOL_LEFT, NULL, 0, 0, A_Back);

    if(s == S_SetGroups && !setlist.loading) {
        link_settings();
        set_text(grp_msg, "Loading...");
        setlist_seen = setlist.seq;
    }
    if(s == S_SetGroups || s == S_SetList)
        setlist_seen = setlist.seq - 1;     // rebuild the list
    if(s == S_SetEdit && set_cur >= 0)
        strlcpy(edit_buf, setlist.item[set_cur].value, sizeof(edit_buf));
    if(gp_learn_fn >= 0 && s != S_Gamepad) {
        link_send("GL,0");
        gp_learn_fn = -1;
        show(gp_learn_box, false);
    }

    if(gp_pairing && s != S_Gamepad) {
        link_send("GP,0");
        gp_pairing = false;
        show(gp_learn_box, false);
    }

    if(s == S_Wifi) {
        action_run(A_WifiScan, 0);
        wifi_mask(1);
        wifi_mask(2);
        lv_textarea_set_text(wifi_ta[3], wifi_host());
        show(wifi_kb, false);
        lv_obj_set_y(wifi_form, 0);
    }

    if(s == S_Sd) {
        files.count = 0;
        files.done = false;
        link_send("FL");
        set_text(sd_msg, "Loading...");
        sd_del_mode_set(false);
    }
    *msg = '\0';
    last_map = 0;
}

static lv_obj_t *crosshair_part (lv_obj_t *parent, int w, int h)
{
    lv_obj_t *o = box(parent, 0, 0, w, h);

    lv_obj_set_style_bg_color(o, C(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);

    return o;
}

static void crosshair (lv_obj_t *parent, int size, lv_obj_t **h, lv_obj_t **v, lv_obj_t **c)
{
    *h = crosshair_part(parent, size * 2 + 1, 2);
    *v = crosshair_part(parent, 2, size * 2 + 1);
    *c = box(parent, 0, 0, size / 2 * 2 + 1, size / 2 * 2 + 1);
    lv_obj_set_style_radius(*c, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_color(*c, C(0xFFFFFF), 0);
    lv_obj_set_style_border_width(*c, 2, 0);
    lv_obj_set_style_shadow_color(*c, C(COL_RING1), 0);
    lv_obj_set_style_shadow_width(*c, size, 0);
    lv_obj_set_style_shadow_spread(*c, size / 3, 0);
    lv_obj_set_style_shadow_opa(*c, 200, 0);
}

// tool size around the crosshair (CNC files with a tool list): a ring as wide as the tool
static lv_obj_t *tool_ring_make (lv_obj_t *parent)
{
    lv_obj_t *r = box(parent, 0, 0, 10, 10);

    lv_obj_remove_flag(r, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_radius(r, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_color(r, C(COL_RING1), 0);
    lv_obj_set_style_border_width(r, 2, 0);
    lv_obj_set_style_bg_color(r, C(COL_RING1), 0);
    lv_obj_set_style_bg_opa(r, 40, 0);
    show(r, false);

    return r;
}

static void tool_ring_move (const map_view_t *v, lv_obj_t *r, int ox, int oy)
{
    int px, py, d = (int)lroundf(preview_tool_r() * 2.0f * v->scale);
    bool on = d >= 8 && mc.online && map_to_px(v, mc.mpos[0], mc.mpos[1], &px, &py);

    show(r, on);
    if(on) {
        lv_obj_set_size(r, d, d);
        lv_obj_set_pos(r, ox + px - d / 2, oy + py - d / 2);
    }
}

static void crosshair_move (const map_view_t *v, lv_obj_t *h, lv_obj_t *vl, lv_obj_t *c, int ox, int oy)
{
    int px, py;
    bool on = mc.online && map_to_px(v, mc.mpos[0], mc.mpos[1], &px, &py);

    show(h, on);
    show(vl, on);
    show(c, on);
    if(on) {
        int hw = lv_obj_get_style_width(h, 0), vh = lv_obj_get_style_height(vl, 0), cw = lv_obj_get_style_width(c, 0);
        lv_obj_set_pos(h, ox + px - hw / 2, oy + py - 1);
        lv_obj_set_pos(vl, ox + px - 1, oy + py - vh / 2);
        lv_obj_set_pos(c, ox + px - cw / 2, oy + py - cw / 2);
    }
}

// Expand icon (two arrows) drawn with lines
static void expand_icon (lv_obj_t *parent)
{
    static lv_point_precise_t a[] = { {4, 20}, {20, 4} }, a1[] = { {12, 4}, {20, 4}, {20, 12} }, a2[] = { {4, 12}, {4, 20}, {12, 20} };
    lv_point_precise_t *pts[] = { a, a1, a2 };
    int n[] = { 2, 3, 3 };

    for(int i = 0; i < 3; i++) {
        lv_obj_t *l = lv_line_create(parent);
        lv_line_set_points(l, pts[i], n[i]);
        lv_obj_set_style_line_width(l, 2, 0);
        lv_obj_set_style_line_color(l, C(0xFFFFFF), 0);
        lv_obj_set_style_line_rounded(l, true, 0);
        lv_obj_align(l, LV_ALIGN_CENTER, 0, 0);
        lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    }
}

// The map card is exactly as wide as the machine area, the position card takes the rest.
static void zbar_make (zbar_t *z, lv_obj_t *parent, int x, int y, int h)
{
    z->h = h;
    z->track = box(parent, x, y, 12, h);
    lv_obj_set_style_radius(z->track, 6, 0);
    lv_obj_set_style_bg_color(z->track, C(COL_TRACK), 0);
    lv_obj_set_style_bg_opa(z->track, LV_OPA_COVER, 0);
    lv_obj_remove_flag(z->track, LV_OBJ_FLAG_CLICKABLE);

    z->band = box(z->track, 0, 0, 12, 3);
    lv_obj_set_style_radius(z->band, 2, 0);
    lv_obj_set_style_bg_color(z->band, C(COL_PWR), 0);
    lv_obj_set_style_bg_opa(z->band, 80, 0);
    lv_obj_remove_flag(z->band, LV_OBJ_FLAG_CLICKABLE);
    show(z->band, false);

    z->zero = box(z->track, -5, 0, 22, 3);
    lv_obj_set_style_bg_color(z->zero, C(COL_PWR), 0);
    lv_obj_set_style_bg_opa(z->zero, LV_OPA_COVER, 0);
    lv_obj_add_flag(z->track, LV_OBJ_FLAG_OVERFLOW_VISIBLE);    // marks are wider than the track

    z->mark = box(z->track, -6, 0, 24, 10);
    lv_obj_set_style_radius(z->mark, 5, 0);
    lv_obj_set_style_bg_color(z->mark, C(COL_RING1), 0);
    lv_obj_set_style_bg_opa(z->mark, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_color(z->mark, C(COL_RING1), 0);
    lv_obj_set_style_shadow_width(z->mark, 10, 0);
    lv_obj_set_style_shadow_opa(z->mark, 180, 0);
}

static void zbar_update (zbar_t *z)
{
    float t = mc.travel[2] > 1.0f ? mc.travel[2] : 100.0f, zmin, zmax;

    // machine Z range: from the work envelope once homed, else from the side of zero the position is on
    if(mc.env_valid && mc.env_min[2] < -0.5f) {
        zmin = mc.env_min[2];
        zmax = zmin + t;
    } else {
        zmin = mc.mpos[2] > 0.5f ? 0.0f : -t;
        zmax = zmin + t;
    }

    float f = constrain((mc.mpos[2] - zmin) / (zmax - zmin), 0.0f, 1.0f);
    lv_obj_set_y(z->mark, (int)lroundf((1.0f - f) * (z->h - 10)));

    float z0 = mc.mpos[2] - mc.wpos[2];     // work zero in machine coordinates
    bool in = z0 >= zmin && z0 <= zmax;
    show(z->zero, mc.online && in);
    if(in)
        lv_obj_set_y(z->zero, (int)lroundf((1.0f - (z0 - zmin) / (zmax - zmin)) * (z->h - 3)));
    show(z->mark, mc.online);

    // Z range of the cutting moves of the previewed file
    bool band = mc.online && preview.valid && preview.has_z;
    if(band) {
        float top = constrain(z0 + preview.z1, zmin, zmax), bot = constrain(z0 + preview.z0, zmin, zmax);
        int y0 = (int)lroundf((1.0f - (top - zmin) / (zmax - zmin)) * z->h);
        int y1 = (int)lroundf((1.0f - (bot - zmin) / (zmax - zmin)) * z->h);
        lv_obj_set_pos(z->band, 0, y0);
        lv_obj_set_height(z->band, max(y1 - y0, 3));
    }
    show(z->band, band);
}

static void layout_main (void)
{
    float x0, y0, x1, y1;
    map_extent(&x0, &y0, &x1, &y1);

    // the canvas fills the card up to the Z bar; the machine area sits in the middle, the grid goes on
    // outside of it (dimmer) to the edges
    int aw = MAP_W - 24 - 34, ah = MAP_H - 24;     // 12 px from the card edge and from the Z bar
    int w = aw, h = ah;
    (void)x0; (void)y0; (void)x1; (void)y1;
    if(w == map_w && h == map_h)
        return;

    map_w = w;
    map_h = h;
    map_view_t dummy;
    map_area_t dummy_area;
    map_render_wait();
    map_render_done(&dummy, &dummy_area);        // a render into the old buffers is thrown away
    free(map_buf);
    free(map_back);
    map_buf = (uint16_t *)ps_calloc(w * h, 2);
    map_back = (uint16_t *)ps_calloc(w * h, 2);
    lv_canvas_set_buffer(map_canvas, map_buf, w, h, LV_COLOR_FORMAT_RGB565);
    map_ox = 12;
    map_oy = 12;
    lv_obj_set_pos(map_canvas, map_ox, map_oy);
    last_map = 0;
}

static void build_topbar (lv_obj_t *s)
{
    b_menu = btn(s, 12, 6, 72, 46, 14, LV_SYMBOL_LIST, NULL, 0, 0, A_Menu);

    pill = box(s, 96, 6, 190, 46);
    lv_obj_set_style_radius(pill, 23, 0);
    lv_obj_set_style_shadow_width(pill, 18, 0);
    lv_obj_set_style_shadow_opa(pill, 120, 0);
    gradient(pill, COL_STATE1, COL_STATE2, LV_GRAD_DIR_HOR);
    pill_lbl = label(pill, &lv_font_montserrat_24, COL_TEXT, "");
    lv_obj_center(pill_lbl);

    lbl_feed = label(s, &lv_font_montserrat_24, 0xEBEEFA, "F 0");
    lv_obj_set_pos(lbl_feed, 300, 15);
    lbl_pwr = label(s, &lv_font_montserrat_24, COL_PWR, "");
    lv_obj_set_pos(lbl_pwr, 400, 15);
    lbl_wcs = label(s, &lv_font_montserrat_24, COL_WCS, "G54");
    lv_obj_set_pos(lbl_wcs, 500, 15);
    b_mode = btn(s, 556, 6, 66, 46, 14, NULL, "PC", 0, 0, A_Mode);    // to the Big-Deck firmware (app_slots.h)
    if(!app_other_deck())
        lv_obj_add_flag(b_mode->obj, LV_OBJ_FLAG_HIDDEN);           // no Big-Deck in the other slot
    lbl_clock = label(s, &lv_font_montserrat_24, 0xEBEEFA, "");     // empty until the time is known
    lv_obj_set_style_text_align(lbl_clock, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_width(lbl_clock, 72);
    lv_obj_set_pos(lbl_clock, 630, 15);
    lbl_batt = label(s, &lv_font_montserrat_18, 0xEBEEFA, "");          // battery and run time, empty without one
    lv_obj_set_pos(lbl_batt, BATT_X, BATT_Y);
    lbl_bt = label(s, &lv_font_montserrat_24, COL_Z, "");               // gamepad controller
    lv_obj_set_pos(lbl_bt, 884, 15);
    lbl_lock = label(s, &lv_font_montserrat_24, COL_ORANGE1, "");       // touch lock
    lv_obj_set_pos(lbl_lock, 848, 15);
    lbl_wifi = label(s, &lv_font_montserrat_24, 0x50506E, LV_SYMBOL_WIFI);
    lv_obj_set_pos(lbl_wifi, 912, 9);
    lv_obj_set_style_pad_all(lbl_wifi, 6, 0);
    lv_obj_set_style_radius(lbl_wifi, 10, 0);
    lv_obj_set_style_bg_color(lbl_wifi, C(COL_RING1), 0);
    lbl_link = label(s, &lv_font_montserrat_24, COL_RED1, LV_SYMBOL_CLOSE);
    lv_obj_set_pos(lbl_link, 978, 15);
}

static void build_main (lv_obj_t *s)
{
    static const char *step_names[] = { "0.01 mm", "0.05 mm", "0.1 mm", "1 mm", "10 mm" };

    // map: machine area, preview, trace, Z bar
    map_card = glass(s, 12, CARD_Y, MAP_W, MAP_H, 18);
    map_canvas = lv_canvas_create(map_card);
    lv_obj_set_style_radius(map_canvas, 12, 0);
    lv_obj_set_style_clip_corner(map_canvas, true, 0);
    tool_ring = tool_ring_make(map_card);
    crosshair(map_card, 14, &tool_h, &tool_v, &tool_c);
    zbar_make(&zbar_main, map_card, MAP_W - 28, 12, MAP_H - 24);
    map_name = label(map_card, &lv_font_montserrat_18, 0xD2D7F0, "");
    lv_obj_set_pos(map_name, 18, 14);
    // machine view before homing: the machine area is not known yet, the job may lie outside the view
    map_hint = label(map_card, &lv_font_montserrat_20, COL_PWR, "Home first to see\nthe job in the machine area");
    lv_obj_set_style_text_align(map_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_bg_color(map_hint, C(0x0A0C1E), 0);
    lv_obj_set_style_bg_opa(map_hint, 210, 0);
    lv_obj_set_style_radius(map_hint, 10, 0);
    lv_obj_set_style_pad_all(map_hint, 12, 0);
    lv_obj_align(map_hint, LV_ALIGN_CENTER, 0, 0);
    show(map_hint, false);
    // round buttons stacked at the right edge next to the Z bar: zoom, view, GO
    b_zoom = btn(map_card, MAP_W - 34 - 64, MAP_H - 70, 56, 56, 28, NULL, NULL, 0, 0, A_Zoom);
    lv_obj_set_style_bg_color(b_zoom->obj, C(0x141632), 0);
    lv_obj_set_style_bg_opa(b_zoom->obj, 220, 0);
    expand_icon(b_zoom->obj);
    b_view = btn(map_card, MAP_W - 34 - 64, MAP_H - 134, 56, 56, 28, LV_SYMBOL_IMAGE, NULL, 0, 0, A_View);
    lv_obj_set_style_bg_color(b_view->obj, C(0x141632), 0);
    lv_obj_set_style_bg_opa(b_view->obj, 220, 0);
    b_corner = btn(map_card, MAP_W - 34 - 64, MAP_H - 198, 56, 56, 28, NULL, "GO", COL_GREEN1, COL_GREEN2, A_None, A_CornerGo, 600);     // hold 0.6 s
    corner_dot = box(map_card, 0, 0, 18, 18);
    lv_obj_remove_flag(corner_dot, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_radius(corner_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(corner_dot, C(COL_PWR), 0);
    lv_obj_set_style_bg_opa(corner_dot, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(corner_dot, C(0x0A0C1E), 0);
    lv_obj_set_style_border_width(corner_dot, 3, 0);
    show(corner_dot, false);
    lv_obj_add_event_cb(map_card, [](lv_event_t *e) {
        if(!preview.valid || view_3d)
            return;
        beep_click();
        corner_sel = (corner_sel + 1) % CORNERS;
    }, LV_EVENT_CLICKED, NULL);

    // position, tapping it opens Go to (not during a job)
    dro_card = glass(s, SIDE_X, CARD_Y, DRO_W, DRO_H, 18);
    lv_obj_add_flag(dro_card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_border_width(dro_card, 2, LV_STATE_PRESSED);
    lv_obj_set_style_border_opa(dro_card, 200, LV_STATE_PRESSED);
    lv_obj_add_event_cb(dro_card, [](lv_event_t *e) {
        if(job_mode)
            return;
        beep_click();
        action_run(A_ScrGoto, 0);
    }, LV_EVENT_CLICKED, NULL);
    for(int i = 0; i < 3; i++) {
        int y = 4 + i * 56;
        lv_obj_t *badge = box(dro_card, 10, y + 10, 36, 36);
        lv_obj_remove_flag(badge, LV_OBJ_FLAG_CLICKABLE);       // a tap on the badge opens Go to as well
        lv_obj_set_style_radius(badge, 10, 0);
        gradient(badge, ax_col[i], lv_color_to_u32(lv_color_darken(C(ax_col[i]), 90)) & 0xFFFFFF, LV_GRAD_DIR_VER);
        lv_obj_t *l = label(badge, &lv_font_montserrat_24, COL_TEXT, i == 0 ? "X" : (i == 1 ? "Y" : "Z"));
        lv_obj_center(l);

        // left: work position centered over the machine position
        dro_val[i] = label(dro_card, &lv_font_montserrat_28, COL_TEXT, "0.00");
        lv_obj_set_style_text_align(dro_val[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_width(dro_val[i], DRO_RIGHT_X - 54);
        lv_obj_set_pos(dro_val[i], 50, y + 4);
        dro_mach[i] = label(dro_card, &lv_font_montserrat_14, COL_MUTED, "");
        lv_obj_set_style_text_align(dro_mach[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_width(dro_mach[i], DRO_RIGHT_X - 54);
        lv_obj_set_pos(dro_mach[i], 50, y + 38);
        // right: selected corner of the preview (Z: deepest cut) centered over the workpiece range
        for(int k = 0; k < 3; k++) {
            dro_rname[i][k] = label(dro_card, &lv_font_montserrat_14, COL_MUTED, "");
            lv_obj_set_pos(dro_rname[i][k], DRO_RIGHT_X, y + 2 + k * 18);
            dro_rval[i][k] = label(dro_card, &lv_font_montserrat_14, COL_TEXT, "");
            lv_obj_set_pos(dro_rval[i][k], DRO_RIGHT_X + DRO_RVAL_DX, y + 2 + k * 18);
        }
    }

    // cutter: diameter, edge side per axis, on/off for X0/Y0 (tool_zero())
    tool_card = glass(s, TOOL_X, CARD_Y, TOOL_W, DRO_H, 18);
    lv_obj_t *tl = label(tool_card, &lv_font_montserrat_14, COL_MUTED, "Cutter D");
    lv_obj_set_width(tl, TOOL_W);
    lv_obj_set_style_text_align(tl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(tl, 0, 6);
    tool_val = label(tool_card, &lv_font_montserrat_24, COL_TEXT, "");
    lv_obj_set_width(tool_val, TOOL_W);
    lv_obj_set_style_text_align(tool_val, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(tool_val, 0, 24);
    int bw = (TOOL_W - 18) / 2;
    for(int i = 0; i < 2; i++) {
        ui_btn_t *b = btn(tool_card, 6 + i * (bw + 6), 56, bw, 36, 10, i ? LV_SYMBOL_UP : LV_SYMBOL_DOWN, NULL, 0, 0,
                          i ? A_ToolUp : A_ToolDn);
        b->tap_on_press = true;
        b->repeat = true;
        b_tool_dir[i] = btn(tool_card, 6 + i * (bw + 6), 96, bw, 32, 10, NULL, "", 0, 0, i ? A_ToolYDir : A_ToolXDir);
    }
    b_tool_on = btn(tool_card, 6, 132, TOOL_W - 12, 34, 10, NULL, "", 0, 0, A_ToolOn);

    // below: jog cross with the step size when idle, overrides and progress during a job;
    // tapping the card outside its buttons opens the large Move screen (not during a job)
    lv_obj_t *act = glass(s, SIDE_X, ACT_Y, SIDE_W, ACT_H, 18);
    lv_obj_add_flag(act, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_border_width(act, 2, LV_STATE_PRESSED);
    lv_obj_set_style_border_opa(act, 200, LV_STATE_PRESSED);
    lv_obj_add_event_cb(act, [](lv_event_t *e) {
        if(job_mode)
            return;
        beep_click();
        action_run(A_ScrMove, 0);
        move_from_main = true;
    }, LV_EVENT_CLICKED, NULL);
    jog_box = box(act, 0, 0, SIDE_W, ACT_H);
    ovr_box = box(act, 0, 0, SIDE_W, ACT_H);
    lv_obj_remove_flag(jog_box, LV_OBJ_FLAG_CLICKABLE);     // a tap between the buttons reaches the card
    lv_obj_remove_flag(ovr_box, LV_OBJ_FLAG_CLICKABLE);

    btn(jog_box, 82, 8, 70, 70, 14, NULL, "Y+", COL_FEED1, COL_FEED2, A_JogYp);
    btn(jog_box, 8, 83, 70, 70, 14, NULL, "X-", COL_FEED1, COL_FEED2, A_JogXm);
    btn(jog_box, 156, 83, 70, 70, 14, NULL, "X+", COL_FEED1, COL_FEED2, A_JogXp);
    btn(jog_box, 82, 158, 70, 70, 14, NULL, "Y-", COL_FEED1, COL_FEED2, A_JogYm);
    btn(jog_box, 156, 8, 70, 70, 14, NULL, "Z+", COL_PWR1, COL_PWR2, A_JogZp);
    btn(jog_box, 156, 158, 70, 70, 14, NULL, "Z-", COL_PWR1, COL_PWR2, A_JogZm);
    // go to X0 Y0 (hold), Z stays; G54 / machine zero like Go to
    b_xy0_mode = btn(jog_box, 236, 8, 76, 70, 14, NULL, "", 0, 0, A_XY0Mode);
    b_xy0_go = btn(jog_box, 236, 83, 76, 70, 14, NULL, "XY0", COL_GREEN1, COL_GREEN2, A_None, A_XY0Go, 600);
    b_mach_mode = btn(jog_box, 236, 158, 76, 70, 14, NULL, "", 0, 0, A_None, A_MachMode, 600);
    for(int i = 0; i < N_VAL(step_val); i++)
        b_step_main[i] = btn(jog_box, 320, 8 + i * 45, 104, 40, 10, NULL, step_names[i], 0, 0, A_Step0 + i);

    static const char *ovr_name[2] = { "Feed", "Power" };     // "Spindle" without the laser mode: update_main()
    for(int i = 0; i < 2; i++) {
        int y = 10 + i * 76;
        uint32_t c1 = i ? COL_PWR1 : COL_FEED1, c2 = i ? COL_PWR2 : COL_FEED2;
        lv_obj_t *l = label(ovr_box, &lv_font_montserrat_20, COL_MUTED, ovr_name[i]);
        ovr_name_lbl[i] = l;
        lv_obj_set_pos(l, 18, y + 14);
        btn(ovr_box, 112, y, 72, 52, 12, LV_SYMBOL_MINUS, NULL, c1, c2, i ? A_PwrDn : A_FeedDn, i ? A_PwrReset : A_FeedReset);
        ovr_val[i] = label(ovr_box, &lv_font_montserrat_32, COL_TEXT, "100 %");
        lv_obj_set_style_text_align(ovr_val[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_width(ovr_val[i], 128);
        lv_obj_set_pos(ovr_val[i], 188, y + 8);
        btn(ovr_box, 320, y, 72, 52, 12, LV_SYMBOL_PLUS, NULL, c1, c2, i ? A_PwrUp : A_FeedUp, i ? A_PwrReset : A_FeedReset);
    }
    lbl_pct = label(ovr_box, &lv_font_montserrat_18, COL_TEXT, "");
    lv_label_set_long_mode(lbl_pct, LV_LABEL_LONG_DOT);
    lv_obj_set_width(lbl_pct, SIDE_W - 36);
    lv_obj_set_pos(lbl_pct, 18, 170);
    prog_track = box(ovr_box, 18, 202, SIDE_W - 36, 12);
    lv_obj_set_style_radius(prog_track, 6, 0);
    lv_obj_set_style_bg_color(prog_track, C(COL_TRACK), 0);
    lv_obj_set_style_bg_opa(prog_track, LV_OPA_COVER, 0);
    prog_fill = box(prog_track, 0, 0, 0, 12);
    lv_obj_set_style_radius(prog_fill, 6, 0);
    gradient(prog_fill, COL_RING1, COL_RING2, LV_GRAD_DIR_HOR);
    show(ovr_box, false);

    // fixed button row, buttons that cannot be used are greyed but never rearranged
    for(int k = 0; k < ROW_N; k++)
        row[k] = btn(s, 12 + k * 126, ROW_Y, 118, ROW_H, 18, NULL, NULL, 0, 0, A_None);

    // question before START when the content does not look like the file type
    start_box = box(s, 0, 0, SCR_W, SCR_H);
    lv_obj_set_style_bg_color(start_box, C(COL_BG2), 0);
    lv_obj_set_style_bg_opa(start_box, 235, 0);
    lv_obj_add_flag(start_box, LV_OBJ_FLAG_CLICKABLE);      // nothing below reacts meanwhile
    lv_obj_t *card = glass(start_box, 212, 130, 600, 340, 18);
    start_text = label(card, &lv_font_montserrat_20, COL_TEXT, "");
    lv_label_set_long_mode(start_text, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(start_text, 544);
    lv_obj_set_pos(start_text, 28, 24);
    btn(card, 28, 244, 260, 72, 16, LV_SYMBOL_PLAY, "Start", COL_RED1, COL_RED2, A_StartYes);
    btn(card, 312, 244, 260, 72, 16, LV_SYMBOL_CLOSE, "Cancel", 0, 0, A_StartNo);
    show(start_box, false);
}

static void build_zoom (lv_obj_t *s)
{
    zoom_buf = (uint16_t *)ps_calloc(SCR_W * SCR_H, 2);
    zoom_back = (uint16_t *)ps_calloc(SCR_W * SCR_H, 2);
    zoom_canvas = lv_canvas_create(s);
    lv_canvas_set_buffer(zoom_canvas, zoom_buf, SCR_W, SCR_H, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(zoom_canvas, 0, 0);
    zbar_make(&zbar_zoom, s, SCR_W - 26, 90, 300);
    ztool_ring = tool_ring_make(s);
    crosshair(s, 24, &ztool_h, &ztool_v, &ztool_c);

    zoom_chip = glass(s, 92, 14, 380, 50, 25);
    lv_obj_set_style_bg_color(zoom_chip, C(0x141632), 0);
    lv_obj_set_style_bg_opa(zoom_chip, 210, 0);
    zoom_dot = box(zoom_chip, 18, 17, 14, 14);
    lv_obj_set_style_radius(zoom_dot, 7, 0);
    lv_obj_set_style_bg_opa(zoom_dot, LV_OPA_COVER, 0);
    zoom_lbl = label(zoom_chip, &lv_font_montserrat_20, COL_TEXT, "");
    lv_obj_set_pos(zoom_lbl, 44, 12);

    b_zback = btn(s, 12, 12, 64, 64, 32, LV_SYMBOL_LEFT, NULL, 0, 0, A_ZoomBack);
    lv_obj_set_style_bg_color(b_zback->obj, C(0x141632), 0);
    lv_obj_set_style_bg_opa(b_zback->obj, 210, 0);

    b_stop = btn(s, SCR_W - 156, SCR_H - 156, 140, 140, 70, LV_SYMBOL_STOP, "STOP", COL_RED1, COL_RED2, A_ZoomStop);
    b_stop->tap_on_press = true;
    lv_obj_set_style_border_width(b_stop->obj, 3, 0);
    lv_obj_set_style_border_color(b_stop->obj, C(0xFFC8C8), 0);
    lv_obj_set_style_border_opa(b_stop->obj, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_color(b_stop->obj, C(0xFF283C), 0);
    lv_obj_set_style_shadow_width(b_stop->obj, 36, 0);
    lv_obj_set_style_shadow_opa(b_stop->obj, 160, 0);
}

static void build_menu (lv_obj_t *s)
{
    struct { const char *icon, *text; uint32_t c1, c2; int tap, hold; } t[] = {
        { LV_SYMBOL_GPS,      "Move",    COL_FEED1, COL_FEED2, A_ScrMove,  A_None },
        { LV_SYMBOL_DOWNLOAD, "Probe Z", COL_FEED1, COL_FEED2, A_ScrProbe, A_None },
        { LV_SYMBOL_CHARGE,   "Laser",   COL_PWR1,  COL_PWR2,  A_ScrLaser, A_None },
        { LV_SYMBOL_SD_CARD,  "SD card", COL_PWR1,  COL_PWR2,  A_ScrSd,    A_None },
        { LV_SYMBOL_SETTINGS, "Settings", COL_GREEN1, COL_GREEN2, A_ScrSettings, A_None },
        { LV_SYMBOL_WIFI,     "WiFi",    0, 0,                 A_ScrWifi,  A_None },
    };

    for(int i = 0; i < 6; i++) {
        ui_btn_t *b = btn(s, 12 + (i % 3) * 338, 80 + (i / 3) * 258, 324, 242, 22, t[i].icon, t[i].text, t[i].c1, t[i].c2, t[i].tap, t[i].hold);
        lv_obj_set_style_text_font(b->icon, &lv_font_montserrat_48, 0);
        lv_obj_set_style_text_font(b->text, &lv_font_montserrat_28, 0);
    }
}

static void build_move (lv_obj_t *s)
{
    move_pos = label(s, &lv_font_montserrat_32, COL_TEXT, "");
    lv_obj_set_pos(move_pos, 24, 74);

    btn(s, 190, 130, 150, 136, 20, LV_SYMBOL_UP, "Y+", COL_FEED1, COL_FEED2, A_JogYp);
    btn(s, 30, 278, 150, 136, 20, LV_SYMBOL_LEFT, "X-", COL_FEED1, COL_FEED2, A_JogXm);
    btn(s, 350, 278, 150, 136, 20, LV_SYMBOL_RIGHT, "X+", COL_FEED1, COL_FEED2, A_JogXp);
    btn(s, 190, 426, 150, 136, 20, LV_SYMBOL_DOWN, "Y-", COL_FEED1, COL_FEED2, A_JogYm);
    btn(s, 540, 130, 150, 214, 20, LV_SYMBOL_UP, "Z+", COL_PWR1, COL_PWR2, A_JogZp);
    btn(s, 540, 350, 150, 212, 20, LV_SYMBOL_DOWN, "Z-", COL_PWR1, COL_PWR2, A_JogZm);

    move_step_lbl = label(s, &lv_font_montserrat_24, COL_MUTED, "");
    lv_obj_set_style_text_align(move_step_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(move_step_lbl, 150);
    lv_obj_set_pos(move_step_lbl, 190, 332);

    static const char *names[] = { "0.01 mm", "0.05 mm", "0.1 mm", "1 mm", "10 mm" };
    for(int i = 0; i < N_VAL(step_val); i++)
        b_step[i] = btn(s, 730, 130 + i * 87, 282, 78, 16, NULL, names[i], 0, 0, A_Step0 + i);
}

// Go to: fields X/Y/Z on the left (tap selects, the keypad types into it), work/machine coordinates and the
// axis order below, keypad with delete, clear and OK on the right
static void build_goto (lv_obj_t *s)
{
    lv_obj_t *t = label(s, &lv_font_montserrat_28, COL_TEXT, "Go to");
    lv_obj_set_pos(t, 24, 74);
    goto_msg = label(s, &lv_font_montserrat_16, COL_MUTED, "Only typed axes move");
    lv_obj_set_pos(goto_msg, 140, 82);

    for(int i = 0; i < 3; i++) {
        int y = 118 + i * 72;
        lv_obj_t *badge = box(s, 12, y + 10, 44, 44);
        lv_obj_set_style_radius(badge, 10, 0);
        gradient(badge, ax_col[i], lv_color_to_u32(lv_color_darken(C(ax_col[i]), 90)) & 0xFFFFFF, LV_GRAD_DIR_VER);
        lv_obj_center(label(badge, &lv_font_montserrat_24, COL_TEXT, i == 0 ? "X" : (i == 1 ? "Y" : "Z")));

        goto_field[i] = glass(s, 66, y, 418, 64, 14);
        lv_obj_add_flag(goto_field[i], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_border_color(goto_field[i], C(COL_RING1), 0);
        lv_obj_add_event_cb(goto_field[i], [](lv_event_t *e) {
            beep_click();
            action_run(A_GField, (int)(intptr_t)lv_event_get_user_data(e));
        }, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        goto_val_lbl[i] = label(goto_field[i], &lv_font_montserrat_36, COL_TEXT, "");
        lv_obj_set_style_text_align(goto_val_lbl[i], LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_width(goto_val_lbl[i], 390);
        lv_obj_align(goto_val_lbl[i], LV_ALIGN_RIGHT_MID, -14, 0);
    }

    b_goto_work = btn(s, 12, 340, 232, 50, 12, NULL, "Workpiece (G54)", 0, 0, A_GMach);
    b_goto_work->arg = 0;
    b_goto_mach = btn(s, 252, 340, 232, 50, 12, NULL, "Machine", 0, 0, A_GMach);
    b_goto_mach->arg = 1;

    lv_obj_t *o = label(s, &lv_font_montserrat_16, COL_MUTED, "Order");
    lv_obj_set_pos(o, 14, 400);
    for(int i = 0; i < GOTO_ORDERS; i++) {
        int x = 12 + (i % 4) * 120, y = 424 + (i / 4) * 58;
        b_goto_order[i] = btn(s, x, y, 112, 50, 12, NULL, goto_order_name[i], 0, 0, A_GOrder);
        b_goto_order[i]->arg = i;
    }

    static const char keys[] = "789456123-0.";
    for(int i = 0; i < 12; i++) {
        char k[2] = { keys[i], 0 };
        ui_btn_t *b = btn(s, 500 + (i % 3) * 172, 74 + (i / 3) * 106, 164, 98, 18, NULL, k, 0, 0, A_GKey);
        lv_obj_set_style_text_font(b->text, &lv_font_montserrat_48, 0);
        b->arg = keys[i];
    }
    btn(s, 500, 500, 164, 88, 18, LV_SYMBOL_BACKSPACE, NULL, 0, 0, A_GDel);
    btn(s, 672, 500, 164, 88, 18, NULL, "C", 0, 0, A_GClr);
    b_goto_go = btn(s, 844, 500, 168, 88, 18, LV_SYMBOL_OK, "OK", COL_GREEN1, COL_GREEN2, A_GGo);
}

// a typed key into the selected field; the first key after selecting a field starts a new value
static void goto_key (char c)
{
    char *v = goto_val[goto_sel];
    size_t n;

    if(goto_fresh || !goto_set[goto_sel]) {
        *v = '\0';
        goto_set[goto_sel] = true;
        goto_fresh = false;
    }
    n = strlen(v);
    // machine coordinates: Z runs from 0 (top) downwards, a typed Z gets its minus by itself
    if(goto_mach && goto_sel == 2 && n == 0 && c != '-') {
        strcpy(v, "-");
        n = 1;
    }
    if(c == '-') {
        if(n == 0)
            strcpy(v, "-");
    } else if(c == '.') {
        if(!strchr(v, '.') && n < sizeof(goto_val[0]) - 2)
            strcat(v, n == 0 || (n == 1 && *v == '-') ? "0." : ".");
    } else if(n < sizeof(goto_val[0]) - 1) {
        v[n] = c;
        v[n + 1] = '\0';
    }
}

// One G0 line per step of the chosen order, only with the typed axes. All lines or none: a missing step
// (e.g. Z first) would make the others run at the wrong place. Returns NULL, or why nothing was sent.
static const char *goto_send (void)
{
    float t[3];
    char cmd[3][64];
    int lines = 0;

    for(int i = 0; i < 3; i++) {
        if(!goto_set[i])
            continue;
        char *end;
        t[i] = strtof(goto_val[i], &end);
        if(end == goto_val[i] || *end)
            return "Not a number - check the values";
    }
    if(goto_mach && goto_set[2] && t[2] > 0.0f)     // machine Z is never above 0
        t[2] = -t[2];

    // homed: the target must lie in the machine area (X, Y from the work envelope, Z from its lower end and the travel)
    if(mc.env_valid) {
        static const char *const out[3] = { "X is outside the machine area", "Y is outside the machine area",
                                            "Z is outside the machine area" };
        for(int i = 0; i < 3; i++) {
            if(!goto_set[i])
                continue;
            float m = goto_mach ? t[i] : t[i] + mc.mpos[i] - mc.wpos[i];
            float lo = mc.env_min[i], hi = i < 2 ? mc.env_max[i] : mc.env_min[2] + mc.travel[2];
            if(i == 2 && mc.travel[2] <= 1.0f)
                continue;       // Z travel not known
            if(m < lo - 0.01f || m > hi + 0.01f)
                return out[i];
        }
    }

    for(int s = 0; s < 3 && goto_order_steps[goto_order][s]; s++) {
        int n = snprintf(cmd[lines], sizeof(cmd[0]), goto_mach ? "G53G0" : "G90G0");
        bool any = false;
        for(const char *a = goto_order_steps[goto_order][s]; *a; a++) {
            int i = *a - 'X';
            if(goto_set[i]) {
                n += snprintf(cmd[lines] + n, sizeof(cmd[0]) - n, "%c%.3f", *a, t[i]);
                any = true;
            }
        }
        if(any)
            lines++;
    }
    if(link_free() < lines)
        return "Not sent: no connection or busy";
    for(int k = 0; k < lines; k++)
        link_cmd(cmd[k]);
    return NULL;
}

static void update_goto (void)
{
    char buf[24];
    bool idle = mc.online && mc.state == STATE_IDLE;
    bool any = goto_set[0] || goto_set[1] || goto_set[2];

    for(int i = 0; i < 3; i++) {
        // untouched: the current position, dimmed (the axis stays there)
        if(goto_set[i])
            set_text(goto_val_lbl[i], *goto_val[i] ? goto_val[i] : " ");
        else {
            snprintf(buf, sizeof(buf), "%.3f", goto_mach ? mc.mpos[i] : mc.wpos[i]);
            set_text(goto_val_lbl[i], buf);
        }
        text_color(goto_val_lbl[i], C(goto_set[i] ? COL_TEXT : COL_MUTED));
        if(lv_obj_get_style_border_width(goto_field[i], 0) != (i == goto_sel ? 3 : 1)) {
            lv_obj_set_style_border_width(goto_field[i], i == goto_sel ? 3 : 1, 0);
            lv_obj_set_style_border_opa(goto_field[i], i == goto_sel ? LV_OPA_COVER : 40, 0);
        }
    }
    btn_set(b_goto_work, NULL, "Workpiece (G54)", goto_mach ? 0 : COL_GREEN1, goto_mach ? 0 : COL_GREEN2, A_GMach);
    btn_set(b_goto_mach, NULL, "Machine", goto_mach ? COL_GREEN1 : 0, goto_mach ? COL_GREEN2 : 0, A_GMach);
    for(int i = 0; i < GOTO_ORDERS; i++)
        btn_set(b_goto_order[i], NULL, goto_order_name[i], i == goto_order ? COL_GREEN1 : 0, i == goto_order ? COL_GREEN2 : 0, A_GOrder);
    btn_enable(b_goto_go, idle && any);
    set_text(goto_msg, !mc.online ? "No connection to the machine" : !idle ? "Only while the machine is idle" :
                       goto_mach ? "Typed axes only, machine Z is negative" : "Only typed axes move, the others stay");
}

static lv_obj_t *value_row (lv_obj_t *s, int y, const char *name, int dn, int up)
{
    lv_obj_t *l = label(s, &lv_font_montserrat_28, COL_MUTED, name);
    lv_obj_set_pos(l, 30, y + 30);
    btn(s, 480, y, 130, 96, 18, LV_SYMBOL_MINUS, NULL, 0, 0, dn);
    lv_obj_t *v = label(s, &lv_font_montserrat_48, COL_TEXT, "");
    lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(v, 230);
    lv_obj_set_pos(v, 620, y + 22);
    btn(s, 860, y, 130, 96, 18, LV_SYMBOL_PLUS, NULL, 0, 0, up);

    return v;
}

static lv_obj_t *msg_label (lv_obj_t *s, int x, int y, int w)
{
    lv_obj_t *l = label(s, &lv_font_montserrat_20, COL_TEXT, "");
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(l, w);
    lv_obj_set_pos(l, x, y);

    return l;
}

static void build_probe (lv_obj_t *s)
{
    probe_plate = value_row(s, 84, "Plate (mm)", A_PlateDn, A_PlateUp);
    probe_feed = value_row(s, 200, "Feed (mm/min)", A_PFeedDn, A_PFeedUp);
    b_probe = btn(s, 12, 330, 440, 254, 22, LV_SYMBOL_DOWNLOAD, "Probe Z (hold)", COL_ORANGE1, COL_ORANGE2, A_None, A_Probe);
    probe_msg = msg_label(s, 480, 340, 520);
    lv_obj_set_style_text_font(probe_msg, &lv_font_montserrat_28, 0);
}

static void build_laser (lv_obj_t *s)
{
    laser_pwr = value_row(s, 84, "Power (%)", A_LPwrDn, A_LPwrUp);
    laser_time = value_row(s, 200, "Pulse (ms)", A_LTimeDn, A_LTimeUp);
    btn(s, 12, 330, 440, 254, 22, LV_SYMBOL_CHARGE, "Fire (hold)", COL_RED1, COL_RED2, A_None, A_Fire);
    laser_msg = msg_label(s, 480, 340, 520);
    lv_obj_set_style_text_font(laser_msg, &lv_font_montserrat_28, 0);
}

// Lists scroll by dragging (capacitive touch) and with a scroll bar on the right, hidden while
// everything fits. Taps on rows still only count when the finger stayed in place (tap_guard).
#define LIST_BAR_W  56

static lv_obj_t *scroll_list (lv_obj_t *s, int x, int y, int w, int h)
{
    lv_obj_t *l = glass(s, x, y, w - LIST_BAR_W - 8, h, 16);

    lv_obj_set_flex_flow(l, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(l, 6, 0);
    lv_obj_set_style_pad_row(l, 6, 0);
    lv_obj_set_scrollbar_mode(l, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(l, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(l, LV_DIR_VER);
    list_track(l);

    lv_obj_t *bar = lv_slider_create(s);
    lv_obj_remove_style_all(bar);
    lv_obj_set_pos(bar, x + w - LIST_BAR_W + 16, y + 30);
    lv_obj_set_size(bar, 22, h - 60);
    lv_obj_set_ext_click_area(bar, 16);
    lv_obj_set_style_radius(bar, 11, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar, C(COL_TRACK), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(bar, 14, LV_PART_KNOB);
    lv_obj_set_style_bg_color(bar, C(COL_RING1), LV_PART_KNOB);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_pad_hor(bar, 12, LV_PART_KNOB);
    lv_obj_set_style_pad_ver(bar, 26, LV_PART_KNOB);
    lv_obj_set_style_shadow_color(bar, C(COL_RING1), LV_PART_KNOB);
    lv_obj_set_style_shadow_width(bar, 10, LV_PART_KNOB);
    lv_obj_set_style_shadow_opa(bar, 150, LV_PART_KNOB);
    lv_slider_set_range(bar, 0, 1);

    // the slider value counts from the bottom, the scroll position from the top
    lv_obj_add_event_cb(bar, [](lv_event_t *e) {
        lv_obj_t *b = (lv_obj_t *)lv_event_get_target(e), *list = (lv_obj_t *)lv_event_get_user_data(e);
        lv_obj_scroll_to_y(list, lv_slider_get_max_value(b) - lv_slider_get_value(b), LV_ANIM_OFF);
    }, LV_EVENT_VALUE_CHANGED, l);

    lv_obj_set_user_data(l, bar);
    show(bar, false);

    return l;
}

// scroll bar range and knob after the list content or position has changed
static void list_bar_sync (lv_obj_t *list)
{
    lv_obj_t *bar = (lv_obj_t *)lv_obj_get_user_data(list);

    lv_obj_update_layout(list);

    int32_t y = lv_obj_get_scroll_y(list), bottom = lv_obj_get_scroll_bottom(list);

    if(bottom < 0 && y > 0) {       // shorter content after a refill
        lv_obj_scroll_to_y(list, max<int32_t>(0, y + bottom), LV_ANIM_OFF);
        y = lv_obj_get_scroll_y(list);
        bottom = lv_obj_get_scroll_bottom(list);
    }

    int32_t range = y + max<int32_t>(0, bottom);

    show(bar, range > 0);
    if(range <= 0 || lv_slider_is_dragged(bar))
        return;
    if(lv_slider_get_max_value(bar) != range)
        lv_slider_set_range(bar, 0, range);
    if(lv_slider_get_value(bar) != range - y)
        lv_slider_set_value(bar, range - y, LV_ANIM_OFF);
}

static lv_obj_t *list_row (lv_obj_t *list, const char *left, const char *right, bool sel)
{
    lv_obj_t *r = lv_button_create(list);

    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, LV_PCT(100), 64);
    lv_obj_set_style_radius(r, 12, 0);
    lv_obj_set_style_bg_color(r, C(sel ? COL_FEED2 : COL_CARD), 0);
    lv_obj_set_style_bg_opa(r, sel ? LV_OPA_COVER : 120, 0);
    lv_obj_set_style_bg_opa(r, 220, LV_STATE_PRESSED);
    tap_guard(r);

    lv_obj_t *l = label(r, &lv_font_montserrat_20, COL_TEXT, left);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_set_width(l, right ? 600 : 880);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 10, 0);

    if(right) {
        lv_obj_t *v = label(r, &lv_font_montserrat_20, COL_PWR, right);
        lv_label_set_long_mode(v, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_width(v, 280);
        lv_obj_align(v, LV_ALIGN_RIGHT_MID, -14, 0);
    }

    return r;
}

static void build_settings (lv_obj_t *groups, lv_obj_t *list, lv_obj_t *edit)
{
    grp_list = scroll_list(groups, 12, CARD_Y, SCR_W - 24, SCR_H - CARD_Y - 12);
    grp_msg = label(groups, &lv_font_montserrat_20, COL_MUTED, "");
    lv_obj_set_pos(grp_msg, 690, 18);

    set_list = scroll_list(list, 12, CARD_Y, SCR_W - 24, SCR_H - CARD_Y - 12);
    set_title = label(list, &lv_font_montserrat_20, COL_MUTED, "");
    lv_label_set_long_mode(set_title, LV_LABEL_LONG_DOT);
    lv_obj_set_width(set_title, 210);
    lv_obj_set_pos(set_title, 690, 18);

    // edit: description on the left, keypad on the right
    ed_title = label(edit, &lv_font_montserrat_36, COL_TEXT, "");
    lv_obj_set_pos(ed_title, 24, 74);
    ed_name = msg_label(edit, 24, 124, 460);
    lv_obj_set_style_text_font(ed_name, &lv_font_montserrat_20, 0);
    ed_now = label(edit, &lv_font_montserrat_20, COL_PWR, "");
    lv_label_set_long_mode(ed_now, LV_LABEL_LONG_DOT);
    lv_obj_set_width(ed_now, 330);
    lv_obj_set_pos(ed_now, 24, 204);
    btn(edit, 368, 190, 116, 52, 12, NULL, "Now", 0, 0, A_KeyNow);
    ed_hint = msg_label(edit, 24, 254, 460);
    lv_obj_set_style_text_font(ed_hint, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(ed_hint, C(COL_MUTED), 0);
    lv_obj_set_height(ed_hint, 66);

    lv_obj_t *entry = glass(edit, 12, 330, 472, 72, 14);
    ed_entry = label(entry, &lv_font_montserrat_36, COL_TEXT, "");
    lv_obj_set_style_text_align(ed_entry, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_width(ed_entry, 440);
    lv_obj_align(ed_entry, LV_ALIGN_RIGHT_MID, -12, 0);

    btn(edit, 12, 414, 150, 174, 18, LV_SYMBOL_BACKSPACE, NULL, 0, 0, A_KeyDel);
    btn(edit, 172, 414, 150, 174, 18, NULL, "C", 0, 0, A_KeyClr);
    b_save = btn(edit, 332, 414, 152, 174, 18, LV_SYMBOL_SAVE, "Save", COL_GREEN1, COL_GREEN2, A_Save);

    static const char keys[] = "789456123-0.";
    for(int i = 0; i < 12; i++) {
        char t[2] = { keys[i], 0 };
        ui_btn_t *k = btn(edit, 500 + (i % 3) * 172, 74 + (i / 3) * 130, 164, 122, 18, NULL, t, 0, 0, A_Key);
        lv_obj_set_style_text_font(k->text, &lv_font_montserrat_48, 0);
        k->arg = keys[i];
        if(keys[i] == '.')
            b_dot = k;
        if(keys[i] == '-')
            b_minus = k;
    }
}

// indices into setlist.item, sorted alphabetically by group (cmp_group) or by name (cmp_name)
static int list_idx[SETTINGS_MAX];

static int cmp_group (const void *a, const void *b)
{
    return strcasecmp(setlist.item[*(const int *)a].group, setlist.item[*(const int *)b].group);
}

static int cmp_name (const void *a, const void *b)
{
    return strcasecmp(setlist.item[*(const int *)a].name, setlist.item[*(const int *)b].name);
}

static void groups_fill (void)
{
    int n = 0;

    lv_obj_clean(grp_list);
    lv_obj_scroll_to_y(grp_list, 0, LV_ANIM_OFF);

    for(int i = 0; i < setlist.count; i++) {
        int j = 0;
        while(j < i && strcmp(setlist.item[j].group, setlist.item[i].group))
            j++;
        if(j == i)
            list_idx[n++] = i;      // first setting of a group
    }
    qsort(list_idx, n, sizeof(int), cmp_group);

    // the display's own entry first, then the groups of the controller
    lv_obj_t *fw = list_row(grp_list, "Display firmware", DISPLAY_VERSION, false);
    lv_obj_add_event_cb(fw, [](lv_event_t *e) {
        if(tap_valid()) {
            show(fw_box, true);
            lv_obj_move_foreground(fw_box);
        }
    }, LV_EVENT_CLICKED, NULL);

    // dimming of this screen: Off, 1, 2, 5, 10, 30 minutes without a job, each tap the next
    char dim[16];
    if(idle_minutes())
        snprintf(dim, sizeof(dim), "%u min", idle_minutes());
    else
        strcpy(dim, "Off");
    lv_obj_t *dr = list_row(grp_list, "Dim display (no job running)", dim, false);
    lv_obj_add_event_cb(dr, [](lv_event_t *e) {
        static const uint8_t steps[] = { 0, 1, 2, 5, 10, 30 };
        if(!tap_valid())
            return;
        int k = 0;
        while(k < (int)sizeof(steps) - 1 && steps[k] != idle_minutes())
            k++;
        uint8_t m = steps[(k + 1) % sizeof(steps)];
        idle_set_minutes(m);
        lv_obj_t *v = lv_obj_get_child((lv_obj_t *)lv_event_get_target(e), 1);
        if(v) {
            if(m)
                lv_label_set_text_fmt(v, "%u min", m);
            else
                lv_label_set_text(v, "Off");
        }
    }, LV_EVENT_CLICKED, NULL);

    for(int k = 0; k < n; k++) {
        int i = list_idx[k];
        lv_obj_t *r = list_row(grp_list, setlist.item[i].group, NULL, false);
        lv_obj_add_event_cb(r, [](lv_event_t *e) {
            if(!tap_valid())
                return;
            strlcpy(set_group, setlist.item[(int)(intptr_t)lv_event_get_user_data(e)].group, sizeof(set_group));
            pending_screen = strcmp(set_group, GP_GROUP) ? S_SetList : S_Gamepad;
        }, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }

    set_text(grp_msg, setlist.loading ? "Loading..." : "");
}

static void settings_fill (void)
{
    char left[64];

    lv_obj_clean(set_list);
    lv_obj_scroll_to_y(set_list, 0, LV_ANIM_OFF);
    set_text(set_title, set_group);

    int n = 0;
    for(int i = 0; i < setlist.count; i++) {
        if(!strcmp(setlist.item[i].group, set_group))
            list_idx[n++] = i;
    }
    qsort(list_idx, n, sizeof(int), cmp_name);

    for(int k = 0; k < n; k++) {
        int i = list_idx[k];
        const setting_t *st = &setlist.item[i];
        snprintf(left, sizeof(left), "$%u  %s", st->id, st->name);
        lv_obj_t *r = list_row(set_list, left, st->value, false);
        lv_obj_add_event_cb(r, [](lv_event_t *e) {
            if(!tap_valid())
                return;
            set_cur = (int)(intptr_t)lv_event_get_user_data(e);
            pending_screen = S_SetEdit;
        }, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
}

static void edit_key (char c)
{
    size_t n = strlen(edit_buf);

    if(c == '<') {
        if(n)
            edit_buf[n - 1] = '\0';
    } else if(c == 'C')
        *edit_buf = '\0';
    else if(c == '-') {
        if(n == 0)
            strcpy(edit_buf, "-");
    } else if(c == '.') {
        if(!strchr(edit_buf, '.') && n < sizeof(edit_buf) - 1)
            strcat(edit_buf, n == 0 ? "0." : ".");
    } else if(n < sizeof(edit_buf) - 1) {
        edit_buf[n] = c;
        edit_buf[n + 1] = '\0';
    }
}

static void update_edit (void)
{
    char buf[96];
    const setting_t *st = set_cur >= 0 ? &setlist.item[set_cur] : NULL;
    bool may_save = mc.online && (mc.state == STATE_IDLE || (mc.state & STATE_ALARM));

    if(st == NULL)
        return;

    snprintf(buf, sizeof(buf), "$%u", st->id);
    set_text(ed_title, buf);
    set_text(ed_name, st->name);
    snprintf(buf, sizeof(buf), "Now: %s %s", st->value, st->unit);
    set_text(ed_now, buf);

    switch(st->type) {
        case Fmt_Bool:         strcpy(buf, "0 = off, 1 = on"); break;
        case Fmt_Bitfield:
        case Fmt_XBitfield:    snprintf(buf, sizeof(buf), "Bits 1, 2, 4..: %s", st->format); break;
        case Fmt_RadioButtons: snprintf(buf, sizeof(buf), "0, 1, 2..: %s", st->format); break;
        case Fmt_AxisMask:     strcpy(buf, "Bits: 1 = X, 2 = Y, 4 = Z"); break;
        default:
            if(*st->min || *st->max)
                snprintf(buf, sizeof(buf), "Range: %s .. %s", st->min, st->max);
            else
                *buf = '\0';
            break;
    }
    set_text(ed_hint, buf);
    set_text(ed_entry, edit_buf);

    btn_enable(b_save, may_save && st->editable && *edit_buf);
    btn_enable(b_dot, st->type == Fmt_Decimal);
    btn_enable(b_minus, st->type == Fmt_Decimal || st->type == Fmt_Integer);

    // after saving: ask for the value again and report whether it was taken
    if(set_verify_at && (int32_t)(millis() - set_verify_at) >= 0) {
        set_verify_at = 0;
        link_setting(st->id);
    }
}

// Stored passwords are shown masked. Tapping such a field empties it for a new password, which is
// visible while typed. Left empty, the stored password stays.
static bool wifi_hidden[3], wifi_cleared[3];

static char *wifi_stored (int i)
{
    return i == 1 ? wifi_cfg.pass : wifi_cfg.ota;
}

static void wifi_mask (int i)
{
    lv_textarea_set_text(wifi_ta[i], wifi_stored(i));
    wifi_hidden[i] = *wifi_stored(i) != '\0';
    wifi_cleared[i] = false;
    lv_textarea_set_password_mode(wifi_ta[i], wifi_hidden[i]);
}

// the typed password, or the stored one when the field was emptied and left empty
static const char *wifi_entry (int i)
{
    const char *t = lv_textarea_get_text(wifi_ta[i]);

    return wifi_cleared[i] && !*t ? wifi_stored(i) : t;
}

#define KB_H    300     // on-screen keyboard

static void build_wifi (lv_obj_t *scr)
{
    // the home network: time and firmware updates (the machine network comes from the bridge)
    static const char *names[4] = { "Home network", "Password", "OTA password", "Name" };
    lv_obj_t *s = wifi_form = box(scr, 0, 0, SCR_W, SCR_H);

    wifi_status = label(s, &lv_font_montserrat_20, COL_TEXT, "");
    lv_label_set_long_mode(wifi_status, LV_LABEL_LONG_DOT);
    lv_obj_set_width(wifi_status, 700);
    lv_obj_set_pos(wifi_status, 24, 84);
    b_wifi_toggle = btn(s, 760, 70, 240, 58, 14, LV_SYMBOL_POWER, NULL, 0, 0, A_WifiToggle);

    wifi_kb = lv_keyboard_create(scr);
    lv_obj_set_size(wifi_kb, SCR_W, KB_H);
    lv_obj_align(wifi_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_text_font(wifi_kb, &lv_font_montserrat_24, 0);
    show(wifi_kb, false);
    lv_obj_add_event_cb(wifi_kb, [](lv_event_t *e) {
        lv_event_code_t code = lv_event_get_code(e);
        if(code == LV_EVENT_READY || code == LV_EVENT_CANCEL) {
            show(wifi_kb, false);
            lv_obj_set_y(wifi_form, 0);
            for(int i = 1; i <= 2; i++) {
                if(wifi_cleared[i] && !*lv_textarea_get_text(wifi_ta[i]))
                    wifi_mask(i);       // nothing typed: the stored password again
            }
        }
    }, LV_EVENT_ALL, NULL);

    // the network is picked from a scan, only the passwords are typed
    wifi_dd = lv_dropdown_create(s);
    lv_obj_set_style_text_font(wifi_dd, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_font(lv_dropdown_get_list(wifi_dd), &lv_font_montserrat_24, 0);
    lv_obj_set_size(wifi_dd, 470, 62);
    lv_obj_set_pos(wifi_dd, 262, 146);
    lv_dropdown_set_options(wifi_dd, "");
    lv_obj_add_event_cb(wifi_dd, [](lv_event_t *e) { wifi_picked = true; }, LV_EVENT_VALUE_CHANGED, NULL);
    btn(s, 760, 146, 240, 62, 14, LV_SYMBOL_REFRESH, "Scan", 0, 0, A_WifiScan);
    b_web = btn(s, 760, 222, 240, 62, 14, NULL, "", 0, 0, A_WebMode);     // web interface off / view / control

    for(int i = 0; i < 4; i++) {
        lv_obj_t *l = label(s, &lv_font_montserrat_24, COL_MUTED, names[i]);
        lv_obj_set_pos(l, 24, 162 + i * 78);
        if(i == 0)
            continue;   // network: dropdown above
        lv_obj_t *ta = wifi_ta[i] = lv_textarea_create(s);
        lv_textarea_set_one_line(ta, true);
        lv_textarea_set_password_mode(ta, false);   // visible while typing, stored ones masked
        lv_textarea_set_password_bullet(ta, "*");
        lv_textarea_set_password_show_time(ta, 0);
        lv_textarea_set_max_length(ta, i == 1 ? 64 : 32);
        if(i == 3)
            lv_textarea_set_accepted_chars(ta, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-");
        lv_obj_set_style_text_font(ta, &lv_font_montserrat_24, 0);
        lv_obj_set_size(ta, 470, 62);
        lv_obj_set_pos(ta, 262, 146 + i * 78);
        lv_obj_add_event_cb(ta, [](lv_event_t *e) {
            lv_obj_t *t = (lv_obj_t *)lv_event_get_target(e);
            int i = (int)(intptr_t)lv_event_get_user_data(e);
            if(i <= 2 && wifi_hidden[i]) {
                lv_textarea_set_text(t, "");
                lv_textarea_set_password_mode(t, false);
                wifi_hidden[i] = false;
                wifi_cleared[i] = true;
            }
            lv_keyboard_set_textarea(wifi_kb, t);
            show(wifi_kb, true);
            lv_obj_move_foreground(wifi_kb);
            lv_obj_set_y(wifi_form, SCR_H - KB_H - 80 - lv_obj_get_y(t));     // the field just above the keyboard
        }, LV_EVENT_FOCUSED, (void *)(intptr_t)i);
    }

    btn(s, 760, 446, 240, 140, 20, LV_SYMBOL_SAVE, "Save", COL_GREEN1, COL_GREEN2, A_WifiSave);
}

// Gamepad button assignment: function, how it is triggered, its button and Change. Change waits
// for the next button pressed on the controller (learn mode of the gamepad plugin).
static void build_gamepad (lv_obj_t *s)
{
    static const char *head[3] = { "Function", "Trigger", "Button" };
    static const int head_x[3] = { 32, 314, 496 };

    b_gp_defaults = btn(s, 760, 70, 240, 58, 14, NULL, "Defaults (hold)", 0, 0, A_None, A_GpDefaults);
    b_gp_pair = btn(s, 300, 70, 220, 58, 14, NULL, "Pair controller", 0, 0, A_GpPair);
    b_gp_forget = btn(s, 530, 70, 220, 58, 14, NULL, "Forget all (hold)", 0, 0, A_None, A_GpForget);
    gp_state_lbl = label(s, &lv_font_montserrat_20, COL_MUTED, "");
    lv_obj_set_pos(gp_state_lbl, 24, 87);

    for(int i = 0; i < 3; i++) {
        lv_obj_t *l = label(s, &lv_font_montserrat_20, COL_MUTED, head[i]);
        lv_obj_set_pos(l, head_x[i], 140);
    }

    lv_obj_t *list = gp_list = scroll_list(s, 12, 172, SCR_W - 24, SCR_H - 172 - 12);

    for(int f = 0; f < GP_FUNCTIONS; f++) {
        lv_obj_t *r = lv_obj_create(list);
        lv_obj_remove_style_all(r);
        lv_obj_set_size(r, LV_PCT(100), 64);
        lv_obj_set_style_radius(r, 12, 0);
        lv_obj_set_style_bg_color(r, C(COL_CARD), 0);
        lv_obj_set_style_bg_opa(r, 120, 0);
        lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(r, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t *l = label(r, &lv_font_montserrat_24, f == 0 ? COL_RED1 : COL_TEXT, gp_fn_name[f]);
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        lv_obj_set_width(l, 270);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 14, 0);
        l = label(r, &lv_font_montserrat_20, COL_MUTED, gp_fn_trigger[f]);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 296, 0);
        gp_key_lbl[f] = label(r, &lv_font_montserrat_24, COL_PWR, "");
        lv_obj_align(gp_key_lbl[f], LV_ALIGN_LEFT_MID, 478, 0);

        lv_obj_t *b = gp_change[f] = lv_button_create(r);
        lv_obj_remove_style_all(b);
        lv_obj_set_size(b, 150, 50);
        lv_obj_align(b, LV_ALIGN_RIGHT_MID, -8, 0);
        lv_obj_set_style_radius(b, 12, 0);
        gradient(b, COL_FEED1, COL_FEED2, LV_GRAD_DIR_VER);
        lv_obj_set_style_bg_color(b, C(COL_CARD), LV_STATE_DISABLED);
        lv_obj_set_style_bg_grad_dir(b, LV_GRAD_DIR_NONE, LV_STATE_DISABLED);
        lv_obj_set_style_text_color(b, C(COL_TEXT), 0);
        lv_obj_set_style_text_color(b, C(COL_MUTED), LV_STATE_DISABLED);
        lv_obj_set_style_border_color(b, C(0xFFFFFF), 0);
        lv_obj_set_style_border_width(b, 2, LV_STATE_PRESSED);
        l = label(b, &lv_font_montserrat_20, COL_TEXT, "Change");
        lv_obj_set_style_text_color(l, C(COL_MUTED), LV_STATE_DISABLED);
        lv_obj_center(l);
        tap_guard(b);
        lv_obj_add_event_cb(b, [](lv_event_t *e) {
            if(tap_valid()) {
                beep_click();
                action_run(A_GpChange, (int)(intptr_t)lv_event_get_user_data(e));
            }
        }, LV_EVENT_CLICKED, (void *)(intptr_t)f);
    }

    // waiting for the button
    gp_learn_box = glass(s, 212, 150, 600, 310, 24);
    lv_obj_set_style_bg_color(gp_learn_box, C(COL_BG2), 0);
    lv_obj_set_style_bg_opa(gp_learn_box, 245, 0);
    lv_obj_add_flag(gp_learn_box, LV_OBJ_FLAG_CLICKABLE);      // nothing below reacts meanwhile
    gp_learn_lbl = label(gp_learn_box, &lv_font_montserrat_28, COL_TEXT, "");
    lv_obj_set_style_text_align(gp_learn_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(gp_learn_lbl, 560);
    lv_obj_align(gp_learn_lbl, LV_ALIGN_TOP_MID, 0, 30);
    gp_learn_time = label(gp_learn_box, &lv_font_montserrat_24, COL_MUTED, "");
    lv_obj_align(gp_learn_time, LV_ALIGN_TOP_MID, 0, 140);
    btn(gp_learn_box, 200, 210, 200, 76, 18, LV_SYMBOL_CLOSE, "Cancel", 0, 0, A_GpCancel);
    show(gp_learn_box, false);
}

// button of a function from the settings list, -1 = not loaded
static int gp_key_of (int f)
{
    for(int i = 0; i < setlist.count; i++) {
        if(setlist.item[i].id == GP_SETTING_FIRST + f)
            return atoi(setlist.item[i].value);
    }

    return -1;
}

static const char *gp_key_text (int k)
{
    return k >= 0 && k < N_VAL(gp_key_name) ? gp_key_name[k] : "?";
}

// The new button for function f: the plugin clears the button's previous function, STOP keeps its button.
static void gp_assign (int f, int k)
{
    char buf[96], cmd[16];
    int other = -1;

    if(k == gp_key_of(f)) {
        snprintf(buf, sizeof(buf), "%s: already %s", gp_fn_name[f], gp_key_text(k));
        banner_show(buf, COL_GREEN2, 2500);
        return;
    }
    if(f != 0 && k == gp_key_of(0)) {
        snprintf(buf, sizeof(buf), "%s is the STOP button - STOP keeps it, choose another", gp_key_text(k));
        banner_show(buf, COL_RED2, 4000);
        beep(3);
        return;
    }

    for(int i = 0; i < GP_FUNCTIONS; i++) {
        if(i != f && gp_key_of(i) == k)
            other = i;
    }

    snprintf(cmd, sizeof(cmd), "$%d=%d", GP_SETTING_FIRST + f, k);
    link_cmd(cmd);
    gp_verify_at = millis() + 400;

    if(other >= 0)
        snprintf(buf, sizeof(buf), "%s: %s - %s has no button now", gp_fn_name[f], gp_key_text(k), gp_fn_name[other]);
    else
        snprintf(buf, sizeof(buf), "%s: %s", gp_fn_name[f], gp_key_text(k));
    banner_show(buf, other >= 0 ? COL_ORANGE2 : COL_GREEN2, other >= 0 ? 4000 : 2500);
}

// Pairing a controller (gamepad plugin 1.2 with its ESP32 firmware, display link 1.1): the state of
// the receiver and the pairing window, which uses the box of the learn mode.
static void gp_pair_poll (void)
{
    static uint32_t shown_col = 0;
    char buf[48];
    uint8_t fl = mc.gp_flags;
    bool esp = mc.online && (fl & GP_ESP32);
    uint32_t col = COL_MUTED;

    if(!mc.online)
        *buf = '\0';
    else if(!fl)
        strcpy(buf, "No gamepad plugin");
    else if(!(fl & GP_ESP32)) {
        strcpy(buf, "Receiver not found");
        col = COL_ORANGE2;
    } else if(fl & GP_PAIRING) {
        snprintf(buf, sizeof(buf), "Pairing open, %u s", mc.gp_pair);
        col = COL_PWR;
    } else if(fl & GP_CONNECTED) {
        strcpy(buf, "Controller connected");
        col = COL_GREEN2;
    } else
        strcpy(buf, "No controller");

    set_text(gp_state_lbl, buf);
    if(col != shown_col) {
        shown_col = col;
        lv_obj_set_style_text_color(gp_state_lbl, C(col), 0);
    }

    btn_enable(b_gp_pair, esp && !gp_pairing && gp_learn_fn < 0);
    btn_enable(b_gp_forget, esp && !gp_pairing && gp_learn_fn < 0);

    if(!gp_pairing)
        return;

    if(mc.online && (fl & GP_PAIRING)) {
        gp_pair_seen = true;
        snprintf(buf, sizeof(buf), "%u s", mc.gp_pair);
        set_text(gp_learn_time, buf);
    } else if(!mc.online) {
        gp_pairing = false;
        show(gp_learn_box, false);
    } else if(gp_pair_seen) {
        gp_pairing = false;
        show(gp_learn_box, false);
        if(fl & GP_CONNECTED)
            banner_show("Controller connected", COL_GREEN2, 2500);
        else
            banner_show("No controller paired", COL_ORANGE2, 3000);
    } else if(millis() - gp_pair_sent > 2500) {
        gp_pairing = false;
        show(gp_learn_box, false);
        banner_show("Receiver does not answer - update its firmware", COL_ORANGE2, 4000);
    }
}

static void update_gamepad (void)
{
    char buf[64];
    bool may = mc.online && (mc.state == STATE_IDLE || (mc.state & STATE_ALARM));

    list_bar_sync(gp_list);
    btn_enable(b_gp_defaults, may && gp_learn_fn < 0 && !gp_pairing && link_idle());
    gp_pair_poll();

    for(int f = 0; f < GP_FUNCTIONS; f++) {
        set_text(gp_key_lbl[f], gp_key_text(gp_key_of(f)));
        if(may == lv_obj_has_state(gp_change[f], LV_STATE_DISABLED)) {
            if(may)
                lv_obj_remove_state(gp_change[f], LV_STATE_DISABLED);
            else
                lv_obj_add_state(gp_change[f], LV_STATE_DISABLED);
        }
    }

    // after a change: read all assignments again, another function may have lost its button
    if(gp_verify_at && (int32_t)(millis() - gp_verify_at) >= 0 && link_idle()) {
        gp_verify_at = 0;
        for(int f = 0; f < GP_FUNCTIONS; f++)
            link_setting(GP_SETTING_FIRST + f);
    }

    if(gp_learn_fn < 0)
        return;

    if(mc.gp_key_seq != gp_key_seen) {
        int f = gp_learn_fn;
        gp_key_seen = mc.gp_key_seq;
        gp_learn_fn = -1;
        show(gp_learn_box, false);
        if(mc.gp_key < 0)
            banner_show("No gamepad", COL_ORANGE2, 3000);
        else
            gp_assign(f, mc.gp_key);
    } else if((int32_t)(millis() - gp_learn_until) >= 0 || !mc.online) {
        link_send("GL,0");
        gp_learn_fn = -1;
        show(gp_learn_box, false);
        banner_show("No button pressed", COL_ORANGE2, 3000);
    } else {
        snprintf(buf, sizeof(buf), "%lu s", (gp_learn_until - millis() + 999) / 1000);
        set_text(gp_learn_time, buf);
    }
}

// Full screen progress of a firmware update, drawn at once (the update blocks the main loop).
void ui_ota_progress (unsigned pct)
{
    char buf[40];

    if(ota_box == NULL) {
        ota_box = box(lv_screen_active(), 0, 0, SCR_W, SCR_H);
        // black with only the progress: writing the flash stalls the PSRAM frame buffer and the picture twitches
        lv_obj_set_style_bg_color(ota_box, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(ota_box, LV_OPA_COVER, 0);
        ota_lbl = label(ota_box, &lv_font_montserrat_24, COL_MUTED, "");
        lv_obj_align(ota_lbl, LV_ALIGN_CENTER, 0, -50);
        lv_obj_t *track = box(ota_box, 212, 320, 600, 22);
        lv_obj_set_style_radius(track, 11, 0);
        lv_obj_set_style_bg_color(track, C(COL_TRACK), 0);
        lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
        ota_bar = box(track, 0, 0, 0, 22);
        lv_obj_set_style_radius(ota_bar, 11, 0);
        gradient(ota_bar, COL_RING1, COL_RING2, LV_GRAD_DIR_HOR);
    }

    lv_obj_move_foreground(ota_box);
    display_backlight(pct > 0 && pct < 100 ? 8 : 100);     // the picture flickers turquoise while the flash is written
    snprintf(buf, sizeof(buf), "%u %%", pct);
    set_text(ota_lbl, buf);
    lv_obj_set_width(ota_bar, 600 * pct / 100);
}

static void build_sd (lv_obj_t *s)
{
    sd_list = scroll_list(s, 12, CARD_Y, 760, SCR_H - CARD_Y - 12);

    btn(s, 784, CARD_Y, 228, 110, 18, LV_SYMBOL_REFRESH, "Refresh", 0, 0, A_SdRefresh);
    sd_msg = msg_label(s, 784, 192, 228);
    lv_obj_set_style_text_font(sd_msg, &lv_font_montserrat_20, 0);
    b_sd_del = btn(s, 784, 330, 228, 76, 16, LV_SYMBOL_TRASH, "Delete", 0, 0, A_SdDel);
    b_sd_run = btn(s, 784, 420, 228, 168, 20, LV_SYMBOL_OK, "Load", COL_GREEN1, COL_GREEN2, A_SdRun);

    // confirmation for deleting the marked files
    sd_del_box = box(s, 0, 0, SCR_W, SCR_H);
    lv_obj_set_style_bg_color(sd_del_box, C(COL_BG2), 0);
    lv_obj_set_style_bg_opa(sd_del_box, 235, 0);
    lv_obj_add_flag(sd_del_box, LV_OBJ_FLAG_CLICKABLE);     // nothing below reacts meanwhile
    lv_obj_t *card = glass(sd_del_box, 212, 90, 600, 420, 18);
    sd_del_text = label(card, &lv_font_montserrat_24, COL_TEXT, "");
    lv_label_set_long_mode(sd_del_text, LV_LABEL_LONG_CLIP);
    lv_obj_set_size(sd_del_text, 544, 290);
    lv_obj_set_pos(sd_del_text, 28, 24);
    btn(card, 28, 324, 260, 72, 16, LV_SYMBOL_TRASH, "Yes", COL_RED1, COL_RED2, A_SdDelYes);
    btn(card, 312, 324, 260, 72, 16, LV_SYMBOL_CLOSE, "No", 0, 0, A_SdDelNo);
    show(sd_del_box, false);
}

static int sd_marked (void)
{
    int n = 0;

    for(int i = 0; i < files.count; i++)
        n += sd_mark[i];

    return n;
}

// row colors and check marks after a tap, without rebuilding the list (that would scroll it to the top)
static void sd_recolor (void)
{
    for(int i = 0; i < files.count && i < sd_rows; i++) {
        bool on = sd_del_mode ? sd_mark[i] : !strcmp(files.name[i], sd_sel);
        lv_obj_set_style_bg_color(sd_row[i], C(on ? (sd_del_mode ? COL_RED1 : COL_FEED2) : COL_CARD), 0);
        lv_obj_set_style_bg_opa(sd_row[i], on ? LV_OPA_COVER : 120, 0);
        show(sd_chk[i], sd_del_mode && sd_mark[i]);
    }
}

static void sd_del_mode_set (bool on)
{
    sd_del_mode = on;
    memset(sd_mark, 0, sizeof(sd_mark));
    sd_del_next = -1;
    show(sd_del_box, false);
    if(files.count > 0)
        sd_recolor();
}

static void sd_fill (void)
{
    lv_obj_clean(sd_list);
    memset(sd_mark, 0, sizeof(sd_mark));
    sd_rows = files.count > 0 ? files.count : 0;

    lv_obj_t *sel_row = NULL;

    for(int i = 0; i < files.count; i++) {
        lv_obj_t *r = sd_row[i] = lv_button_create(sd_list);
        lv_obj_remove_style_all(r);
        lv_obj_set_size(r, LV_PCT(100), 64);
        lv_obj_set_style_radius(r, 12, 0);
        tap_guard(r);
        lv_obj_t *l = label(r, &lv_font_montserrat_20, COL_TEXT, files.name[i]);
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        lv_obj_set_width(l, 580);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 14, 0);
        sd_chk[i] = label(r, &lv_font_montserrat_24, COL_TEXT, LV_SYMBOL_OK);
        lv_obj_align(sd_chk[i], LV_ALIGN_RIGHT_MID, -14, 0);
        if(!strcmp(files.name[i], sd_sel))
            sel_row = r;
        // only colors change here, the list itself is rebuilt in update_screen() for a new file list
        lv_obj_add_event_cb(r, [](lv_event_t *e) {
            if(!tap_valid() || sd_del_next >= 0)
                return;
            int i = (int)(intptr_t)lv_event_get_user_data(e);
            if(sd_del_mode)
                sd_mark[i] = !sd_mark[i];
            else {
                ui_select_file(files.name[i]);
            }
            sd_dirty = true;
        }, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }

    sd_recolor();
    // a new list starts at the selected file, so it is visible without scrolling
    if(sel_row) {
        lv_obj_update_layout(sd_list);
        lv_obj_scroll_to_view(sel_row, LV_ANIM_OFF);
    }
}

// ------------------------------------------------------------------------
// Actions
// ------------------------------------------------------------------------

// Laser or CNC mode of the controller ($32): .gcode/.gc files select the laser mode, .nc files the CNC mode,
// other types leave it. In the CNC mode the output stays on in rapids and at standstill, in the laser mode the
// spindle goes off in rapids: START needs the mode of the file.
#define MODE_CNC        0
#define MODE_LASER      1
#define MODE_WAIT_MS 5000           // no confirmation for this long after $32: given up
static int mode_want = -1;          // to be set, -1 = nothing
static bool mode_sent = false;
static uint32_t mode_at = 0;        // time of the request
static uint16_t mode_refused, mode_err;

static int file_mode (const char *name)
{
    const char *ext = strrchr(name, '.');

    if(ext == NULL)
        return -1;
    if(!strcasecmp(ext, ".nc"))
        return MODE_CNC;
    return !strcasecmp(ext, ".gcode") || !strcasecmp(ext, ".gc") ? MODE_LASER : -1;
}

static void mode_request (int mode)
{
    mode_want = mode;
    mode_sent = false;
}

// the controller has confirmed the mode the selected file needs
static bool mode_ok (void)
{
    int m = file_mode(sd_sel);

    return m < 0 || (mode_want < 0 && mc.mode == m);
}

// what does not fit the file type in the content, NULL = nothing. Milling files cut below Z0 or at several
// depths, laser files do not.
static const char *content_warning (void)
{
    int m = file_mode(sd_sel);

    if(m < 0)
        return NULL;
    const char *pn = *preview.name == '/' ? preview.name + 1 : preview.name;
    if(preview.loading || !preview.valid || strcmp(pn, *sd_sel == '/' ? sd_sel + 1 : sd_sel))
        return "The content of this file is not checked (no preview).";

    bool mill = preview.has_z && (preview.z0 < -0.02f || preview.z1 - preview.z0 > 0.05f);
    if(m == MODE_CNC && !mill)
        return "This .nc file has no cutting depth. If it is a laser file, the beam can stay on in rapids and at standstill.";
    if(m == MODE_LASER && mill)
        return "This laser file has cutting depths like a milling file. In the laser mode the spindle goes off in rapids.";
    return NULL;
}

// web interface: it cannot ask, so only a file that fits
bool ui_start_ok (void)
{
    return mode_ok() && content_warning() == NULL;
}

static void mode_poll (void)
{
    if(mode_want < 0)
        return;

    if(!mode_sent) {
        // only at standstill with the output off, after the commands before it; waits until then
        if(!mc.online || mc.state != STATE_IDLE || (mc.flags & (DL_FLAG_SD_JOB | DL_FLAG_SPINDLE_ON | DL_FLAG_LASER_TEST)) ||
            probe_seq != P_Off || !link_idle())
            return;
        if(mc.mode == mode_want && millis() - mode_at > 500) {     // nothing to do (and no older change under way)
            mode_want = -1;
            return;
        }
        char cmd[16];
        snprintf(cmd, sizeof(cmd), "$32=%d", mode_want);
        mode_refused = mc.refused_seq;
        mode_err = mc.err_seq;
        if(link_cmd(cmd)) {
            mode_sent = true;
            mode_at = millis();
        }
        return;
    }

    if(mc.online && link_idle() && mc.mode == mode_want) {
        if(mode_want == MODE_CNC)
            banner_show("CNC mode  -  laser unplugged?", COL_ORANGE2, 4000);
        else
            banner_show("Laser mode", COL_GREEN2, 2500);
        mode_want = -1;
    } else if(mc.refused_seq != mode_refused || mc.err_seq != mode_err || millis() - mode_at > MODE_WAIT_MS) {
        banner_show("Laser/CNC mode not changed", COL_RED2, 5000);
        mode_want = -1;
    }
}

// also used by the web interface
void ui_select_file (const char *name)
{
    mode_request(file_mode(name));
    strlcpy(sd_sel, name, sizeof(sd_sel));
    link_preview(sd_sel);
    sd_dirty = true;
}

const char *ui_selected_file (void)
{
    return sd_sel;
}

// Settings are written SAVE_DELAY_MS after the last change and only when they differ from the stored ones:
// writing the flash stalls the PSRAM for a moment (video underrun), a tap on a button must not do that.
#define SAVE_DELAY_MS   2000
static uint32_t save_at = 0;        // 0 = nothing to save

static void save_cfg (void)
{
    save_at = millis() | 1;
}

static void save_poll (void)
{
    if(!save_at || millis() - save_at < SAVE_DELAY_MS)
        return;
    save_at = 0;

    decltype(cfg) stored = {};
    if(prefs.getBytesLength("cfg") != sizeof(cfg) || prefs.getBytes("cfg", &stored, sizeof(stored)) != sizeof(stored) ||
        memcmp(&stored, &cfg, sizeof(cfg)))
        prefs.putBytes("cfg", &cfg, sizeof(cfg));
    if(prefs.getUChar("gorder", 0) != goto_order)
        prefs.putUChar("gorder", goto_order);
    if(prefs.getBool("gmach", false) != goto_mach)
        prefs.putBool("gmach", goto_mach);
    if(prefs.getFloat("tool_d", 6.0f) != tool_d_user)
        prefs.putFloat("tool_d", tool_d_user);
    if(prefs.getUChar("tool_neg", 3) != tool_neg)
        prefs.putUChar("tool_neg", tool_neg);
}

// Jog step shared with the controller (gamepad D-pad, Share cycles it): the controller reports its step in
// $GS. The first report after a (re)connect gets the step of the display, later changes come from Share.
static int jog_step_seen = -1;          // step last reported by the controller, -1 = not since the connect
static uint16_t jog_step_seq = 0;
static uint32_t jog_step_sent = 0;      // a report sent before the controller had our step is ignored

static void jog_step_send (void)
{
    char body[8];

    snprintf(body, sizeof(body), "JS,%u", cfg.step);
    link_send(body);
    jog_step_seen = cfg.step;
    jog_step_sent = millis();
}

static void jog_step_poll (void)
{
    if(!mc.online) {
        jog_step_seen = -1;
        return;
    }
    if(mc.jog_step_seq == jog_step_seq)
        return;
    jog_step_seq = mc.jog_step_seq;

    int s = min<int>(mc.jog_step, N_VAL(step_val) - 1);
    if(jog_step_seen < 0) {
        if(s != cfg.step)
            jog_step_send();
        jog_step_seen = cfg.step;
    } else if(s != jog_step_seen && millis() - jog_step_sent > 1500) {
        jog_step_seen = s;
        cfg.step = (uint8_t)s;
        save_cfg();
    }
}

// cutter card: stored with the other settings (save_poll()), own keys so that "cfg" keeps its size
static void tool_save (void)
{
    save_cfg();
}

// X0/Y0: with the cutter card on, the axis gets -/+ radius (the tool touches the edge from outside)
static void tool_zero (int axis)
{
    char cmd[40];
    float v = tool_on ? (tool_neg & (1 << axis) ? -tool_d : tool_d) / 2.0f : 0.0f;

    snprintf(cmd, sizeof(cmd), "G10L20P0%c%.3f", "XY"[axis], v);
    link_cmd(cmd);
}

static void jog (int axis, float dir)
{
    char cmd[48];

    snprintf(cmd, sizeof(cmd), "$J=G91G21%c%.3fF%d", "XYZ"[axis], dir * step_val[cfg.step], JOG_FEED);
    link_cmd(cmd);
}

static void probe_start (void)
{
    if(probe_seq != P_Off)
        return;
    if(!mc.online || mc.state != STATE_IDLE) {
        strcpy(msg, "Only while the machine is idle");
        return;
    }
    if(mc.flags & DL_FLAG_PROBE_ON) {
        strcpy(msg, "Probe already triggered!");
        return;
    }

    float dist = PROBE_MAX_DIST;
    if(mc.env_valid) {
        float room = mc.mpos[2] - mc.env_min[2] - 0.5f;
        if(room < dist)
            dist = room;
    }
    if(dist < 1.0f) {
        strcpy(msg, "Too close to Z min");
        return;
    }

    // absolute target: no G91 that would stay set when the probe ends in an alarm
    char cmd[48];
    snprintf(cmd, sizeof(cmd), "G90G38.2Z%.3fF%u", mc.wpos[2] - dist, probe_feed_val[cfg.probe_feed]);
    if(!link_cmd(cmd)) {
        strcpy(msg, "Not sent: no connection or busy");
        return;
    }
    probe_seq = P_Start;
    probe_slow = probe_feed_val[cfg.probe_feed] <= PROBE_SLOW_FEED;     // slow already: one pass
    probe_t0 = millis();
    probe_stops = link_stops;
    probe_refused = mc.refused_seq;
    probe_err = mc.err_seq;
    strcpy(msg, "Probing...");
}

// end of the sequence: the main screen is shown meanwhile, so also as a banner
static void probe_end (const char *text, bool ok)
{
    probe_seq = P_Off;
    strlcpy(msg, text, sizeof(msg));
    banner_show(text, ok ? COL_GREEN2 : COL_ORANGE2, ok ? 2500 : 5000);
}

// G38.2 has been sent: wait until it has run, the second pass, then set Z0 (plate thickness) and retract
static void probe_poll (void)
{
    if(probe_seq == P_Off)
        return;

    if(mc.state & (STATE_ALARM | STATE_ESTOP)) {
        probe_end("Probe failed (alarm)", false);
        return;
    }

    // Hold/Stop, command not taken, connection lost or a job running: Z0 must not be set any more
    // (the "last probe made contact" flag may still be the one of an earlier probe)
    if(!mc.online || link_stops != probe_stops || mc.refused_seq != probe_refused || mc.err_seq != probe_err ||
        (mc.flags & DL_FLAG_SD_JOB)) {
        probe_end(link_stops != probe_stops ? "Probe stopped, check Z0" : "Probe ended by an error, check Z0", false);
        return;
    }

    switch(probe_seq) {
        case P_Start:
            if(mc.state != STATE_IDLE) {
                if(link_idle())             // accepted, this is the probe move
                    probe_seq = P_Busy;
            }
            else if(link_idle() && millis() - probe_t0 > 1500) {
                probe_end("Probe command rejected", false);
            }
            break;

        case P_Busy:
            if(mc.state == STATE_IDLE) {
                if((mc.flags & DL_FLAG_PROBE_OK) && !probe_slow) {
                    probe_z = mc.wpos[2];
                    probe_low = probe_z - PROBE_SLOW_DIST;
                    if(mc.env_valid)        // not below the end of the axis
                        probe_low = max(probe_low, probe_z - max(mc.mpos[2] - mc.env_min[2] - 0.1f, 0.0f));
                    char cmd[48];
                    snprintf(cmd, sizeof(cmd), "G90G0Z%.3f", probe_z + PROBE_BACK);
                    if(link_cmd(cmd)) {
                        probe_seq = P_Back;
                        probe_t0 = millis();
                    } else
                        probe_end("Contact, but Z0 not set (no connection)", false);
                } else if(mc.flags & DL_FLAG_PROBE_OK) {
                    // Z is the plate thickness now, the retract goes to an absolute height above it
                    char cmd[48];
                    snprintf(cmd, sizeof(cmd), "G10L20P0Z%.3f", cfg.plate);
                    bool sent = link_free() >= 2 && link_cmd(cmd);
                    snprintf(cmd, sizeof(cmd), "G90G0Z%.3f", cfg.plate + PROBE_RETRACT);
                    if(sent && link_cmd(cmd))
                        probe_seq = P_Done;
                    else
                        probe_end("Contact, but Z0 not set (no connection)", false);
                } else
                    probe_end("No contact, Z0 not set", false);
            }
            break;

        case P_Back:        // up between the passes
            if(link_idle() && mc.state == STATE_IDLE && mc.wpos[2] > probe_z + PROBE_BACK - 0.02f) {
                char cmd[48];
                snprintf(cmd, sizeof(cmd), "G90G38.2Z%.3fF%u", probe_low, PROBE_SLOW_FEED);
                if(mc.flags & DL_FLAG_PROBE_ON)
                    probe_end("Probe still in contact, Z0 not set", false);
                else if(link_cmd(cmd)) {
                    probe_slow = true;
                    probe_seq = P_Start;
                    probe_t0 = millis();
                } else
                    probe_end("Contact, but Z0 not set (no connection)", false);
            } else if(millis() - probe_t0 > 5000)
                probe_end("Probe did not move up, Z0 not set", false);
            break;

        case P_Done:
            if(link_idle() && mc.state == STATE_IDLE) {
                probe_end("Z0 set", true);
            }
            break;

        default:
            break;
    }
}

// selected corner of the stock (path widened by the tool radius), work coordinates
static float corner_pos (int axis)
{
    float r = preview_tool_r();
    float lo = (axis ? preview.y0 : preview.x0) - r, hi = (axis ? preview.y1 : preview.x1) + r;

    if(corner_sel == CORNER_MID)
        return (lo + hi) / 2.0f;
    if(axis)
        return corner_sel == CORNER_UR || corner_sel == CORNER_UL ? hi : lo;
    return corner_sel == CORNER_LR || corner_sel == CORNER_UR ? hi : lo;
}

// tool center with its cutting edge on the selected corner of the stock, the tool outside the stock
// (touching it from outside, to align the stock): moved outwards by the tool radius (the middle stays)
static float tool_pos (int axis)
{
    float r = preview_tool_r(), c = corner_pos(axis);
    float mid = ((axis ? preview.y0 : preview.x0) + (axis ? preview.y1 : preview.x1)) / 2.0f;

    return corner_sel == CORNER_MID ? c : (c < mid ? c - r : c + r);
}

static void action_run (int action, int arg)
{
    char cmd[80];

    switch(action) {
        case A_Menu:        screen_show(S_Menu); break;
        case A_Mode: {
            // restart into the Big-Deck firmware: the link to the machine ends, so not while a job runs
            // through the display (SD jobs of the controller go on)
            bool idle = !mc.online || mc.state == STATE_IDLE || (mc.state & (STATE_ALARM | STATE_ESTOP)) ||
                        (mc.flags & DL_FLAG_SD_JOB);
            if(!idle)
                banner_show("Not while a job runs (SD jobs go on)", COL_ORANGE2, 3000);
            else {
                banner_show("Starting the Big-Deck ...", COL_GREEN2, 5000);
                lv_refr_now(NULL);
                if(!app_switch(false))      // restarts when it works
                    banner_show("Big-Deck firmware not found in the other app slot", COL_ORANGE2, 3000);
            }
            break;
        }
        case A_Back:
            screen_show(screen == S_Menu || screen == S_Goto || (screen == S_Move && move_from_main) ? S_Main : screen == S_SetEdit ? S_SetList :
                        screen == S_SetList || screen == S_Gamepad ? S_SetGroups : S_Menu);
            break;
        case A_ScrSettings: screen_show(S_SetGroups); break;
        case A_ScrWifi:     screen_show(S_Wifi); break;
        case A_WifiToggle:
            wifi_cfg.enabled = !wifi_cfg.enabled;
            wifi_apply();
            break;
        case A_WebMode:
            wifi_set_web_mode((wifi_web_mode() + 1) % 3);
            if(wifi_web_mode() == 2 && !*wifi_cfg.ota)
                banner_show("Web control needs an OTA password", COL_ORANGE2, 3000);
            break;
        case A_FwOk:
            wifi_update_mode(true);
            break;
        case A_FwCancel:
            wifi_update_mode(false);
            show(fw_box, false);
            break;
        case A_WifiScan:
            wifi_scan_start();
            wifi_scanning = true;
            wifi_picked = false;
            lv_dropdown_set_options(wifi_dd, "Searching...");
            break;
        case A_WifiSave:
            // the network shown in the list: when picked, or when none is stored yet (the first one of the list
            // is preselected, picking it again changes nothing)
            if((wifi_picked || !*wifi_cfg.ssid) && !wifi_scanning && lv_dropdown_get_option_count(wifi_dd) && wifi_scan_result() > 0)
                lv_dropdown_get_selected_str(wifi_dd, wifi_cfg.ssid, sizeof(wifi_cfg.ssid));
            if(wifi_entry(1) != wifi_cfg.pass)
                strlcpy(wifi_cfg.pass, wifi_entry(1), sizeof(wifi_cfg.pass));
            if(wifi_entry(2) != wifi_cfg.ota)
                strlcpy(wifi_cfg.ota, wifi_entry(2), sizeof(wifi_cfg.ota));
            wifi_mask(1);
            wifi_mask(2);
            wifi_set_host(lv_textarea_get_text(wifi_ta[3]));
            lv_textarea_set_text(wifi_ta[3], wifi_host());
            show(wifi_kb, false);
            lv_obj_set_y(wifi_form, 0);
            wifi_apply();
            banner_show(*wifi_cfg.ota ? "WiFi settings saved" : "Saved - updates are off without OTA password",
                         COL_GREEN2, 2500);
            break;
        case A_GpChange:
            if(mc.online && (mc.state == STATE_IDLE || (mc.state & STATE_ALARM)) && gp_learn_fn < 0 && !gp_pairing) {
                gp_learn_fn = arg;
                gp_learn_until = millis() + 10000;
                gp_key_seen = mc.gp_key_seq;
                link_send("GL,1");
                snprintf(cmd, sizeof(cmd), "%s\nPress a button on the controller", gp_fn_name[arg]);
                set_text(gp_learn_lbl, cmd);
                set_text(gp_learn_time, "10 s");
                show(gp_learn_box, true);
                lv_obj_move_foreground(gp_learn_box);
            }
            break;
        case A_GpDefaults:     // STOP first, so no default meets STOP on its button
            if(mc.online && (mc.state == STATE_IDLE || (mc.state & STATE_ALARM)) && link_idle()) {
                for(int f = 0; f < GP_FUNCTIONS; f++) {
                    snprintf(cmd, sizeof(cmd), "$%d=%u", GP_SETTING_FIRST + f, gp_default_key[f]);
                    link_cmd(cmd);
                }
                gp_verify_at = millis() + 400;
                banner_show("Gamepad defaults restored", COL_GREEN2, 2500);
            }
            break;
        case A_GpCancel:
            if(gp_pairing) {
                link_send("GP,0");
                gp_pairing = false;
            } else {
                link_send("GL,0");
                gp_learn_fn = -1;
            }
            show(gp_learn_box, false);
            break;
        case A_GpPair:
            if(mc.online && (mc.gp_flags & GP_ESP32) && !gp_pairing && gp_learn_fn < 0) {
                link_send("GP,1");
                gp_pairing = true;
                gp_pair_seen = false;
                gp_pair_sent = millis();
                set_text(gp_learn_lbl, "Pairing open\nPS4: hold Share + PS");
                set_text(gp_learn_time, "60 s");
                show(gp_learn_box, true);
                lv_obj_move_foreground(gp_learn_box);
            }
            break;
        case A_GpForget:
            if(mc.online && (mc.gp_flags & GP_ESP32) && !gp_pairing && gp_learn_fn < 0) {
                link_send("GP,2");
                banner_show("All controllers forgotten - pair one again", COL_ORANGE2, 4000);
            }
            break;
        case A_Key:         edit_key((char)arg); break;
        case A_KeyDel:      edit_key('<'); break;
        case A_KeyClr:      edit_key('C'); break;
        case A_KeyNow:
            if(set_cur >= 0)
                strlcpy(edit_buf, setlist.item[set_cur].value, sizeof(edit_buf));
            break;
        case A_Save:
            if(set_cur >= 0 && *edit_buf) {
                snprintf(cmd, sizeof(cmd), "$%u=%s", setlist.item[set_cur].id, edit_buf);
                link_cmd(cmd);
                set_verify = true;
                set_verify_at = millis() + 400;
            }
            break;
        case A_JobReset:
            link_rt(CMD_RESET);
            job_error = false;
            banner_hide();
            break;
        case A_Home:        link_cmd("$H"); screen_show(S_Main); break;
        case A_Unlock:      link_cmd("$X"); break;
        case A_Reset:       link_rt(CMD_RESET); break;
        case A_ForceUnlock: link_rt(CMD_RESET); unlock_pending = true; break;
        case A_ZeroX:       tool_zero(0); break;
        case A_ZeroY:       tool_zero(1); break;
        case A_ToolDn:      tool_d = max(0.0f, roundf(tool_d * 100.0f - max(arg, 1)) / 100.0f); tool_d_user = tool_d; tool_save(); break;
        case A_ToolUp:      tool_d = min(25.0f, roundf(tool_d * 100.0f + max(arg, 1)) / 100.0f); tool_d_user = tool_d; tool_save(); break;
        case A_ToolXDir:    tool_neg ^= 1; tool_save(); break;
        case A_ToolYDir:    tool_neg ^= 2; tool_save(); break;
        case A_ToolOn:      tool_on = !tool_on; break;
        case A_XY0Mode:     goto_mach = !goto_mach; save_cfg(); break;
        case A_XY0Go:
            if(mc.online && mc.state == STATE_IDLE)
                link_cmd(goto_mach ? "G53G0X0Y0" : "G90G0X0Y0");
            break;
        case A_ZeroZ:       link_cmd("G10L20P0Z0"); break;
        case A_Hold:        link_rt(CMD_FEED_HOLD); break;
        case A_Resume:      link_rt(CMD_CYCLE_START); break;
        case A_Load:        screen_show(S_Sd); break;
        case A_SdRun:       // the file is loaded, it starts with START (hold) on the main screen
            if(*sd_sel)
                screen_show(S_Main);
            break;
        case A_MachMode:
            if(mc.online && mc.state == STATE_IDLE && mode_want < 0)
                mode_request(mc.mode == MODE_LASER ? MODE_CNC : MODE_LASER);
            break;
        case A_StartNo:     show(start_box, false); break;
        case A_Start:
        case A_StartYes:
            show(start_box, false);
            if(*sd_sel && mc.online && mc.state == STATE_IDLE && mode_ok()) {
                const char *why = action == A_Start ? content_warning() : NULL;
                if(why) {
                    char t[256];
                    snprintf(t, sizeof(t), "%s\n\n%s\n\nStart anyway in the %s mode?", sd_sel, why,
                             mc.mode == MODE_LASER ? "laser" : "CNC");
                    set_text(start_text, t);
                    show(start_box, true);
                    lv_obj_move_foreground(start_box);
                    break;
                }
                snprintf(cmd, sizeof(cmd), "$F=/%s", sd_sel);
                link_cmd(cmd);
                screen_show(S_Main);
            }
            break;
        case A_FeedDn:      link_rt(CMD_OVR_FEED_MINUS); break;
        case A_FeedUp:      link_rt(CMD_OVR_FEED_PLUS); break;
        case A_FeedReset:   link_rt(CMD_OVR_FEED_RESET); break;
        case A_PwrDn:       link_rt(CMD_OVR_SPIN_MINUS); break;
        case A_PwrUp:       link_rt(CMD_OVR_SPIN_PLUS); break;
        case A_PwrReset:    link_rt(CMD_OVR_SPIN_RESET); break;
        case A_Zoom:        screen_show(S_Zoom); break;
        case A_ZoomBack:    screen_show(S_Main); break;
        case A_View:        // machine area -> preview -> 3D (CNC files) -> machine area
#if PREVIEW_3D
            if(view_preview && !view_3d && preview.has_depth)
                view_3d = true;
            else {
                view_preview = !view_preview;
                view_3d = false;
            }
#else
            view_preview = !view_preview;
#endif
            last_map = 0;
            break;
        case A_CornerGo:
            if(preview.valid && mc.online && mc.state == STATE_IDLE) {
                snprintf(cmd, sizeof(cmd), "G90G0X%.3fY%.3f", tool_pos(0), tool_pos(1));     // tool edge on the corner
                link_cmd(cmd);
            }
            break;
        case A_ZoomStop:
            // first tap: feed hold and laser off, then ABORT resets
            if((mc.state & STATE_HOLD) && (mc.flags & DL_FLAG_HOLD_DONE)) {
                if(abort_ready())
                    link_rt(CMD_RESET);
            } else {
                link_rt(CMD_FEED_HOLD);
                stop_req = true;
                stop_at = millis();
            }
            break;
        case A_ScrMove:     move_from_main = false; screen_show(S_Move); break;
        case A_ScrGoto:
            for(int i = 0; i < 3; i++)
                goto_set[i] = false;
            goto_sel = 0;
            goto_fresh = true;
            screen_show(S_Goto);
            break;
        case A_GField:      goto_sel = constrain(arg, 0, 2); goto_fresh = true; break;
        case A_GKey:        goto_key((char)arg); break;
        case A_GDel:
            if(goto_set[goto_sel]) {
                size_t n = strlen(goto_val[goto_sel]);
                if(n)
                    goto_val[goto_sel][n - 1] = '\0';
                goto_fresh = false;
            }
            break;
        case A_GClr:        goto_set[goto_sel] = false; goto_fresh = true; break;     // back to "stays"
        case A_GOrder:
            goto_order = constrain(arg, 0, GOTO_ORDERS - 1);
            save_cfg();
            break;
        case A_GMach:
            if(goto_mach != !!arg) {
                goto_mach = !!arg;
                save_cfg();
                // to machine coordinates with a positive Z typed: shown with its minus as it will be sent
                char *z = goto_val[2];
                if(goto_mach && goto_set[2] && *z && *z != '-' && strtof(z, NULL) > 0.0f && strlen(z) < sizeof(goto_val[2]) - 1) {
                    memmove(z + 1, z, strlen(z) + 1);
                    *z = '-';
                }
            }
            break;
        case A_GGo: {
            const char *why = goto_send();
            if(why == NULL)
                screen_show(S_Main);
            else
                banner_show(why, COL_ORANGE2, 3000);
            break;
        }
        case A_ScrProbe:    screen_show(S_Probe); break;
        case A_ScrLaser:    screen_show(S_Laser); break;
        case A_ScrSd:       screen_show(S_Sd); break;
        case A_JogXm:       jog(0, -1); break;
        case A_JogXp:       jog(0, 1); break;
        case A_JogYm:       jog(1, -1); break;
        case A_JogYp:       jog(1, 1); break;
        case A_JogZm:       jog(2, -1); break;
        case A_JogZp:       jog(2, 1); break;
        case A_Step0: case A_Step1: case A_Step2: case A_Step3: case A_Step4:
            cfg.step = action - A_Step0;
            jog_step_send();
            save_cfg();
            break;
        case A_PlateDn:     cfg.plate = max(0.0f, cfg.plate - 0.1f); save_cfg(); break;
        case A_PlateUp:     cfg.plate = min(50.0f, cfg.plate + 0.1f); save_cfg(); break;
        case A_PFeedDn:     if(cfg.probe_feed) cfg.probe_feed--; save_cfg(); break;
        case A_PFeedUp:     if(cfg.probe_feed < N_VAL(probe_feed_val) - 1) cfg.probe_feed++; save_cfg(); break;
        case A_Probe:       probe_start(); break;
        case A_LPwrDn:      if(cfg.laser_pwr) cfg.laser_pwr--; save_cfg(); break;
        case A_LPwrUp:      if(cfg.laser_pwr < N_VAL(laser_pwr_val) - 1) cfg.laser_pwr++; save_cfg(); break;
        case A_LTimeDn:     if(cfg.laser_time) cfg.laser_time--; save_cfg(); break;
        case A_LTimeUp:     if(cfg.laser_time < N_VAL(laser_time_val) - 1) cfg.laser_time++; save_cfg(); break;
        case A_Fire:
            snprintf(cmd, sizeof(cmd), "LF,%u,%u", laser_pwr_val[cfg.laser_pwr], laser_time_val[cfg.laser_time]);
            link_send(cmd);
            break;
        case A_SdRefresh:   screen_show(S_Sd); break;
        case A_SdDel:       sd_del_mode_set(!sd_del_mode); break;
        case A_SdDelAsk:
            if(sd_del_mode && sd_marked()) {
                char buf[420];
                int n = sd_marked(), len = snprintf(buf, sizeof(buf), "Delete %d file%s?\n", n, n == 1 ? "" : "s");
                for(int i = 0, shown = 0; i < files.count && len < (int)sizeof(buf); i++) {
                    if(!sd_mark[i])
                        continue;
                    if(++shown > 7) {
                        len += snprintf(buf + len, sizeof(buf) - len, "\n... and %d more", n - 7);
                        break;
                    }
                    len += snprintf(buf + len, sizeof(buf) - len, "\n%s", files.name[i]);
                }
                set_text(sd_del_text, buf);
                show(sd_del_box, true);
                lv_obj_move_foreground(sd_del_box);
            }
            break;
        case A_SdDelYes:
            show(sd_del_box, false);
            sd_del_total = sd_marked();
            sd_del_done = 0;
            sd_del_next = 0;
            break;
        case A_SdDelNo:     show(sd_del_box, false); break;
        default:            break;
    }
}

// ------------------------------------------------------------------------
// Update
// ------------------------------------------------------------------------

static void state_info (char *text, uint32_t *c1, uint32_t *c2)
{
    *c1 = COL_STATE1;
    *c2 = COL_STATE2;

    if(!mc.online) {
        strcpy(text, "NO LINK");
        *c1 = *c2 = 0x50506E;
    } else if(mc.state & STATE_ESTOP) {
        strcpy(text, "E-STOP");
        *c1 = COL_RED1; *c2 = COL_RED2;
    } else if(mc.state & STATE_ALARM) {
        switch(mc.alarm) {
            case ALARM_HARD_LIMIT:      strcpy(text, "HARD LIM"); break;
            case ALARM_SOFT_LIMIT:      strcpy(text, "SOFT LIM"); break;
            case ALARM_ABORT_CYCLE:     strcpy(text, "ABORTED"); break;
            case ALARM_PROBE_INITIAL:
            case ALARM_PROBE_CONTACT:   strcpy(text, "PROBE ERR"); break;
            case ALARM_HOMING_RESET:
            case ALARM_HOMING_DOOR:
            case ALARM_HOMING_PULLOFF:
            case ALARM_HOMING_APPROACH: strcpy(text, "HOME FAIL"); break;
            case ALARM_ESTOP:           strcpy(text, "E-STOP"); break;
            case ALARM_HOMING_REQUIRED: strcpy(text, "NO HOME"); break;
            case ALARM_LIMITS_ENGAGED:  strcpy(text, "LIMIT ON"); break;
            default:                    sprintf(text, "ALARM %u", mc.alarm); break;
        }
        *c1 = COL_RED1; *c2 = COL_RED2;
    } else if(mc.state & STATE_SAFETY_DOOR) {
        strcpy(text, "DOOR");
        *c1 = COL_ORANGE1; *c2 = COL_ORANGE2;
    } else if(mc.state & STATE_HOMING) {
        strcpy(text, "Homing");
        *c1 = COL_PWR1; *c2 = COL_PWR2;
    } else if(mc.state & STATE_HOLD) {
        strcpy(text, "Hold");
        *c1 = COL_ORANGE1; *c2 = COL_ORANGE2;
    } else if(mc.state & STATE_TOOL_CHANGE) {
        strcpy(text, "Tool");
        *c1 = COL_ORANGE1; *c2 = COL_ORANGE2;
    } else if(mc.state & STATE_JOG)
        strcpy(text, "Jog");
    else if(mc.state & STATE_CYCLE)
        strcpy(text, "Running");
    else if(mc.state & STATE_CHECK_MODE) {
        strcpy(text, "Check");
        *c1 = COL_ORANGE1; *c2 = COL_ORANGE2;
    } else if(mc.state & STATE_SLEEP) {
        strcpy(text, "Sleep");
        *c1 = *c2 = 0x50506E;
    } else {
        strcpy(text, "Idle");
        *c1 = COL_GREEN1; *c2 = COL_GREEN2;
    }
}

static void update_topbar (void)
{
    static uint32_t pc1 = 1, pc2 = 1;
    char buf[48];
    uint32_t c1, c2;

    state_info(buf, &c1, &c2);
    set_text(pill_lbl, buf);
    if(c1 != pc1 || c2 != pc2) {
        pc1 = c1;
        pc2 = c2;
        gradient(pill, c1, c2, LV_GRAD_DIR_HOR);
        lv_obj_set_style_shadow_color(pill, C(c1), 0);
    }

    snprintf(buf, sizeof(buf), "F %.0f", mc.feed);
    set_text(lbl_feed, buf);
    if(mc.mode == 1 && mc.s_max > 0.0f)
        snprintf(buf, sizeof(buf), "P %.0f %%", mc.s * 100.0f / mc.s_max);
    else
        snprintf(buf, sizeof(buf), "S %.0f", mc.s);
    set_text(lbl_pwr, buf);
    snprintf(buf, sizeof(buf), "G%u", 54 + mc.wcs);
    set_text(lbl_wcs, buf);

    time_t now = time(NULL);
    if(CLOCK && wifi_time_valid())
        strftime(buf, sizeof(buf), "%H:%M", localtime(&now));
    else
        *buf = '\0';
    set_text(lbl_clock, buf);

    // battery: symbol and percent, orange below 20 %, red below 10 %
    if(battery_present()) {
        int p = battery_percent();
        const char *sym = p >= 90 ? LV_SYMBOL_BATTERY_FULL : p >= 60 ? LV_SYMBOL_BATTERY_3 : p >= 35 ? LV_SYMBOL_BATTERY_2
                        : p >= 10 ? LV_SYMBOL_BATTERY_1 : LV_SYMBOL_BATTERY_EMPTY;
        int m = battery_minutes();
        if(m >= 0)
            snprintf(buf, sizeof(buf), "%s %d%%  %d:%02d", sym, p, m / 60, m % 60);
        else
            snprintf(buf, sizeof(buf), "%s %d%%", sym, p);
        set_text(lbl_batt, buf);
        text_color(lbl_batt, C(p < 10 ? COL_RED1 : p < 20 ? COL_ORANGE1 : 0xEBEEFA));
    } else
        set_text(lbl_batt, "");

    // Bluetooth symbol while a gamepad controller is connected, red with its buttons enabled (Options)
    bool pad = mc.online && (mc.gp_flags & GP_CONNECTED);
    set_text(lbl_bt, pad ? LV_SYMBOL_BLUETOOTH : "");
    set_text(lbl_lock, touch_locked ? LV_SYMBOL_EYE_CLOSE : "");
    text_color(lbl_bt, C(mc.gp_flags & GP_ENABLED ? COL_RED1 : COL_Z));

    link_path_t lp = usb_link_path();
    set_text(lbl_link, !mc.online ? LV_SYMBOL_CLOSE : lp == Path_Usb ? LV_SYMBOL_USB : lp == Path_Wifi ? LV_SYMBOL_WIFI : LV_SYMBOL_OK);
    // WiFi symbol: the home network only (the machine network shows in the link symbol right of it),
    // hidden with "Home: Off", grey while switched on but in the machine network (the display has one
    // radio, it goes home for the time and updates only), orange connecting, green connected; with a sender
    // connected over WiFi it is shown dark on a cyan badge, clearly different from a connection over USB
    bool sender = wifi_sender();
    wifi_state_t home = wifi_home_state();
    set_text(lbl_wifi, sender || (wifi_cfg.enabled && *wifi_cfg.ssid) ? LV_SYMBOL_WIFI : "");
    bg_opa(lbl_wifi, sender ? LV_OPA_COVER : LV_OPA_TRANSP);
    text_color(lbl_wifi, C(sender ? COL_BG2 : home == Wifi_Connected ? COL_GREEN1 :
                           home == Wifi_Connecting ? COL_ORANGE1 : 0x50506E));
    text_color(lbl_link, C(mc.online ? COL_GREEN1 : COL_RED1));
}

static void update_main_buttons (void)
{
    bool idle = mc.online && mc.state == STATE_IDLE;
    bool alarm = mc.online && (mc.state & (STATE_ALARM | STATE_ESTOP));
    bool held = !!(mc.state & (STATE_HOLD | STATE_TOOL_CHANGE));
    bool hold_done = (mc.state & STATE_HOLD) && (mc.flags & DL_FLAG_HOLD_DONE);

    btn_set(row[0], LV_SYMBOL_HOME, "Home", COL_FEED1, COL_FEED2, A_None, A_Home);
    btn_enable(row[0], idle || alarm);

    // RESET while a critical alarm waits for a reset, HOLD 3S while homing is required, UNLOCK otherwise.
    // After an SD job error grblHAL refuses jogs until a reset, RESET is offered then too.
    if(job_error && !alarm && !job_mode) {
        btn_set(row[1], LV_SYMBOL_WARNING, "Reset", COL_ORANGE1, COL_ORANGE2, A_JobReset);
        btn_enable(row[1], mc.online);
    } else if(mc.flags & DL_FLAG_BLOCKING) {
        btn_set(row[1], LV_SYMBOL_WARNING, "Reset", COL_RED1, COL_RED2, A_Reset);
        btn_enable(row[1], true);
    } else if(alarm && (mc.flags & DL_FLAG_HOMING_LOCK)) {
        btn_set(row[1], LV_SYMBOL_REFRESH, "Hold 3s", COL_ORANGE1, COL_ORANGE2, A_None, A_ForceUnlock, FORCE_UNLOCK_MS);
        btn_enable(row[1], !!(mc.flags & DL_FLAG_FORCE_UNLOCK));
    } else {
        btn_set(row[1], LV_SYMBOL_REFRESH, "Unlock", alarm ? COL_ORANGE1 : 0, alarm ? COL_ORANGE2 : 0, A_Unlock);
        btn_enable(row[1], alarm && !(mc.flags & DL_FLAG_LIMIT_ON));
    }

    btn_set(row[2], LV_SYMBOL_GPS, "X0", COL_FEED1, COL_FEED2, A_None, A_ZeroX);
    btn_enable(row[2], idle);
    btn_set(row[3], LV_SYMBOL_GPS, "Y0", COL_FEED1, COL_FEED2, A_None, A_ZeroY);
    btn_enable(row[3], idle);
    btn_set(row[4], LV_SYMBOL_DOWN, "Z0", COL_FEED1, COL_FEED2, A_None, A_ZeroZ);
    btn_enable(row[4], idle);
    btn_set(row[5], LV_SYMBOL_SD_CARD, "SD card", 0, 0, A_Load);
    btn_enable(row[5], idle);

    // HOLD while running, STOP (hold to abort) once the hold is complete
    if(hold_done)
        btn_set(row[6], LV_SYMBOL_STOP, "Stop", COL_RED1, COL_RED2, A_None, A_Reset);
    else
        btn_set(row[6], LV_SYMBOL_PAUSE, "Hold", COL_ORANGE1, COL_ORANGE2, A_Hold, A_None, LONG_PRESS_MS, true);
    btn_enable(row[6], hold_done || (mc.online && (mc.state & (STATE_CYCLE | STATE_JOG))));

    // RESUME after a hold, START (hold) with a loaded file
    if(held) {
        btn_set(row[7], LV_SYMBOL_PLAY, "Resume", COL_GREEN1, COL_GREEN2, A_Resume);
        btn_enable(row[7], true);
    } else {
        bool ready = idle && *sd_sel && mode_ok();
        btn_set(row[7], LV_SYMBOL_PLAY, "Start", ready ? COL_GREEN1 : 0, ready ? COL_GREEN2 : 0, A_None, A_Start);
        btn_enable(row[7], ready);
    }
}

// m:ss, or h:mm h for long jobs (8 h jobs fit the progress line)
static void duration (char *buf, size_t size, uint32_t secs, bool hours)
{
    if(hours)
        snprintf(buf, size, "%lu:%02lu h", (unsigned long)(secs / 3600), (unsigned long)(secs / 60 % 60));
    else
        snprintf(buf, size, "%lu:%02lu", (unsigned long)(secs / 60), (unsigned long)(secs % 60));
}

static uint32_t prog_t = 0;             // last update of the progress line
static bool prog_job_reset = true;      // no job shown: the next job line comes at once

// estimated job time of a file from its preview, 0 = unknown (no preview of that file, older controller plugin)
static uint32_t est_secs (const char *name)
{
    if(*name == '/')
        name++;
    const char *pn = *preview.name == '/' ? preview.name + 1 : preview.name;

    return !preview.loading && *name && !strcmp(name, pn) ? preview.est_secs : 0;
}

static void est_text (char *buf, size_t size, uint32_t secs)
{
    char d[12];

    duration(d, sizeof(d), secs, secs >= 3600);
    snprintf(buf, size, "approx. %s", d);
}

static void update_main (void)
{
    char buf[96];
    bool idle = mc.online && mc.state == STATE_IDLE;

    for(int i = 0; i < 3; i++) {
        snprintf(buf, sizeof(buf), "%.2f", mc.wpos[i]);
        set_text(dro_val[i], buf);
        snprintf(buf, sizeof(buf), "machine %.2f", mc.mpos[i]);
        set_text(dro_mach[i], buf);
    }
    for(int i = 0; i < 3; i++) {
        // X/Y: cutting edge of the tool facing the selected corner, stock (path + tool radius) - both only
        // with a tool list -, path; Z: top (where Z0 is set) and the cut range
        const char *name[3] = { "", "", "" };
        char val[3][32] = { "", "", "" };
        float r = preview_tool_r();
        if(preview.valid && i < 2) {
            float lo = i ? preview.y0 : preview.x0, hi = i ? preview.y1 : preview.x1;
            int k = 0;
            if(r > 0.0f) {
                // cutting edge of the tool on the side facing the selected corner (0 = edge on the corner)
                float c = corner_pos(i), mid = (lo + hi) / 2.0f;
                name[k] = "tool";
                snprintf(val[k++], sizeof(val[0]), "%.2f", corner_sel == CORNER_MID ? mc.wpos[i] : (c < mid ? mc.wpos[i] + r : mc.wpos[i] - r));
                name[k] = "stock";
                snprintf(val[k++], sizeof(val[0]), "%.1f..%.1f", lo - r, hi + r);
            }
            name[k] = "path";
            snprintf(val[k], sizeof(val[0]), "%.1f..%.1f", lo, hi);
        } else if(preview.valid && preview.has_z) {
            name[0] = "top";
            snprintf(val[0], sizeof(val[0]), "%.2f", preview.z1);
            name[1] = "cut";
            snprintf(val[1], sizeof(val[1]), "%.1f..%.1f", preview.z1, preview.z0);
        }
        for(int k = 0; k < 3; k++) {
            set_text(dro_rname[i][k], name[k]);
            set_text(dro_rval[i][k], val[k]);
        }
    }

    // cutter card: a new preview sets the diameter from the tool list of the file, 0 without one;
    // green frame while X0/Y0 take the radius off
    static uint16_t tool_seq = 0;
    if(preview.seq != tool_seq) {
        tool_seq = preview.seq;
        if(preview.valid)
            tool_d = constrain(roundf(preview.tool_d * 100.0f) / 100.0f, 0.0f, 25.0f);
    }
    snprintf(buf, sizeof(buf), "%.2f", tool_d);
    set_text(tool_val, buf);
    for(int i = 0; i < 2; i++)
        set_text(b_tool_dir[i]->text, tool_neg & (1 << i) ? (i ? "Y -" : "X -") : (i ? "Y +" : "X +"));
    if(tool_on != (b_tool_on->c1 != 0))
        btn_colors(b_tool_on, tool_on ? COL_GREEN1 : 0, tool_on ? COL_GREEN2 : 0);
    set_text(b_tool_on->text, tool_on ? LV_SYMBOL_OK " On" : "Off");
    border_color(tool_card, C(tool_on ? COL_GREEN1 : 0xFFFFFF));
    lv_opa_t bo = tool_on ? 255 : 40;
    if(lv_obj_get_style_border_opa(tool_card, 0) != bo)
        lv_obj_set_style_border_opa(tool_card, bo, 0);
    int bwid = tool_on ? 2 : 1;
    if(lv_obj_get_style_border_width(tool_card, 0) != bwid)
        lv_obj_set_style_border_width(tool_card, bwid, 0);

    set_text(b_xy0_mode->text, goto_mach ? "Mach" : "G54");
    btn_enable(b_xy0_go, idle);

    // laser/CNC mode: orange while it is not the one of the loaded file (START is locked then)
    if(!idle)
        show(start_box, false);
    bool m_ok = !*sd_sel || mode_ok(), laser = mc.mode == MODE_LASER;
    btn_set(b_mach_mode, NULL, laser ? "Laser" : mc.mode == MODE_CNC ? "CNC" : "Lathe",
            m_ok ? (laser ? COL_PWR1 : COL_FEED1) : COL_ORANGE1, m_ok ? (laser ? COL_PWR2 : COL_FEED2) : COL_ORANGE2,
            A_None, A_MachMode, 600);
    btn_enable(b_mach_mode, idle && mode_want < 0);

    // jog cross when idle, overrides and progress during a job
    show(jog_box, !job_mode);
    show(ovr_box, job_mode);
    if(job_mode) {
        snprintf(buf, sizeof(buf), "%u %%", mc.ov_feed);
        set_text(ovr_val[0], buf);
        snprintf(buf, sizeof(buf), "%u %%", mc.ov_spindle);
        set_text(ovr_val[1], buf);
        set_text(ovr_name_lbl[1], mc.mode == 1 ? "Power" : "Spindle");

        // progress bar and job line once a second (at once when the job starts)
        bool due = prog_job_reset || millis() - prog_t >= 1000;
        prog_job_reset = false;
        if(due)
            prog_t = millis();

        bool sd = mc.pct >= 0;
        show(prog_track, sd);
        if(sd) {
            int w = (SIDE_W - 36) * mc.pct / 1000;
            if(due && lv_obj_get_style_width(prog_fill, 0) != w)
                lv_obj_set_width(prog_fill, w);
            uint32_t est = est_secs(mc.job);
            // real speed: progress since the job was first seen in the time without holds
            uint32_t run = job_run_ms / 1000;
            int done = mc.pct - max(job_pct0, 0);
            if((done >= 20 && run >= 10) || (est && job_secs >= 2)) {
                // elapsed of the estimated total, and when it ends (or the time left without a clock).
                // With the estimate of the controller: up to 5 % its time left, from 5 to 20 % moving over to
                // the time left from the real speed, which alone counts from 20 %.
                uint32_t left = done >= 20 ? (uint32_t)((uint64_t)run * (1000 - mc.pct) / done) : 0;
                if(est) {
                    uint32_t left_est = (uint32_t)((uint64_t)est * (1000 - mc.pct) / 1000);
                    float w = done <= 50 ? 0.0f : (done >= 200 ? 1.0f : (done - 50) / 150.0f);
                    left = (uint32_t)(left_est * (1.0f - w) + left * w);
                }
                char el[12], tot[12], end[16];
                bool h = job_secs + left >= 3600;
                duration(el, sizeof(el), job_secs, h);
                duration(tot, sizeof(tot), job_secs + left, h);
                if(CLOCK && wifi_time_valid()) {
                    time_t t = time(NULL) + left;
                    strftime(end, sizeof(end), "ends %H:%M", localtime(&t));
                } else {
                    char l[12];
                    duration(l, sizeof(l), left, h);
                    snprintf(end, sizeof(end), "%s left", l);
                }
                if(job_joined)      // its start is not known
                    snprintf(buf, sizeof(buf), "%d %%    %s", mc.pct / 10, end);
                else
                    snprintf(buf, sizeof(buf), "%d %%    %s of %s    %s", mc.pct / 10, el, tot, end);
            } else if(job_joined)
                snprintf(buf, sizeof(buf), "%d %%", mc.pct / 10);
            else
                snprintf(buf, sizeof(buf), "%d %%    %lu:%02lu elapsed", mc.pct / 10, job_secs / 60, job_secs % 60);
        } else if(job_joined)
            strcpy(buf, "Job running");
        else
            snprintf(buf, sizeof(buf), "Job    %lu:%02lu elapsed", job_secs / 60, job_secs % 60);
        if(due)
            set_text(lbl_pct, buf);
        set_text(map_name, sd ? mc.job : "");
    } else {
        prog_job_reset = true;
        for(int i = 0; i < N_VAL(step_val); i++)
            btn_set(b_step_main[i], NULL, lv_label_get_text(b_step_main[i]->text), i == cfg.step ? COL_GREEN1 : 0,
                     i == cfg.step ? COL_GREEN2 : 0, A_Step0 + i);
        for(int i = 0; i < n_btns; i++)
            if(btns[i].tap >= A_JogXm && btns[i].tap <= A_JogZp)
                btn_enable(&btns[i], mc.online && (idle || (mc.state & STATE_JOG)));
    }

    update_main_buttons();

    // a new preview switches to the preview view, the button toggles between preview and machine area
    if(preview.seq != preview_seen) {
        preview_seen = preview.seq;
        view_preview = preview.valid;
        view_3d = false;
        corner_sel = CORNER_LL;
        last_map = 0;
    }
    bool pv = view_preview && preview.valid;
#if PREVIEW_3D
    bool p3 = pv && view_3d && preview.has_depth && !job_mode;     // a job shows its progress in the flat view
#else
    bool p3 = false;
#endif
    show(map_hint, !job_mode && !pv && preview.valid && !mc.env_valid);
    btn_enable(b_view, preview.valid);
    // the icon shows the next view
#if PREVIEW_3D
    set_text(b_view->icon, pv && !p3 && preview.has_depth && !job_mode ? "3D" : (pv ? LV_SYMBOL_GPS : LV_SYMBOL_IMAGE));
#else
    set_text(b_view->icon, pv ? LV_SYMBOL_GPS : LV_SYMBOL_IMAGE);
#endif
    if(!job_mode)
    {
        if(pv && est_secs(preview.name)) {
            char e[24];
            est_text(e, sizeof(e), est_secs(preview.name));
            snprintf(buf, sizeof(buf), "%s    %s", preview.name, e);
        } else
            strlcpy(buf, pv ? preview.name : (preview.loading ? "Loading preview..." : (*sd_sel ? sd_sel : "")), sizeof(buf));
        set_text(map_name, buf);
    }

#if PREVIEW_3D
    // 3D view: the tool is part of the image, a move draws it anew (at the redraw interval)
    static float t3_last[3];
    map_3d_tool(p3 && mc.online, mc.wpos[0], mc.wpos[1], mc.wpos[2], preview.tool_d > 0.0f ? preview.tool_d : TOOL3D_D);
    if(p3 && mc.online && memcmp(t3_last, mc.wpos, sizeof(t3_last)) && millis() - last_map >= MAP_REDRAW_MS && !map_render_busy()) {
        memcpy(t3_last, mc.wpos, sizeof(t3_last));
        last_map = 0;
    }
#endif

    layout_main();
    if(map_back && (map_changed() || !last_map) && millis() - last_map >= MAP_REDRAW_MS && !map_render_busy()) {
        map_view_t v;
#if PREVIEW_3D
        if(p3)
            map_view_3d(&v, map_w, map_h);
        else
#endif
        if(pv)
            map_view_preview(&v, map_w, map_h);
        else
            map_view_full(&v, map_w, map_h);
        if(map_render_start(map_back, map_buf, &v, pv, MAP_TAG_MAIN))     // 10 mm grid in the preview, 50 mm for the whole machine
            last_map = millis();
    }
    tool_ring_move(&map_v, tool_ring, map_ox, map_oy);
    crosshair_move(&map_v, tool_h, tool_v, tool_c, map_ox, map_oy);
    zbar_update(&zbar_main);

    // selected corner: dot in the map, GO moves there (idle, not during a job)
    int cx, cy;
    bool dot = preview.valid && mc.online &&
               map_to_px(&map_v, corner_pos(0) + mc.mpos[0] - mc.wpos[0], corner_pos(1) + mc.mpos[1] - mc.wpos[1], &cx, &cy);
    show(corner_dot, dot);
    if(dot)
        lv_obj_set_pos(corner_dot, map_ox + cx - 9, map_oy + cy - 9);

    show(b_corner->obj, pv && !p3 && !job_mode);
    btn_enable(b_corner, pv && !p3 && !job_mode && idle);
}

// after the STOP tap in the zoom view the hold comes to an end, then the laser/spindle is switched off;
// on every screen, the zoom view may be left meanwhile
static void stop_poll (void)
{
    static bool was_done = false;
    bool done = (mc.state & STATE_HOLD) && (mc.flags & DL_FLAG_HOLD_DONE);
    if(done && !was_done)
        hold_done_at = millis();
    was_done = done;

    if(!stop_req)
        return;

    if(mc.state & STATE_HOLD) {
        if(mc.flags & DL_FLAG_HOLD_DONE) {
            if(mc.flags & DL_FLAG_SPINDLE_ON)
                link_rt(CMD_OVR_SPIN_STOP);
            stop_req = false;
        }
    } else if(millis() - stop_at > 2000)    // the next status lines may still be from before the hold
        stop_req = false;
}

static void update_zoom (void)
{
    char buf[64];
    bool hold_done = (mc.state & STATE_HOLD) && (mc.flags & DL_FLAG_HOLD_DONE);

    if(hold_done) {
        btn_set(b_stop, LV_SYMBOL_CLOSE, "ABORT", COL_RED1, COL_RED2, A_ZoomStop);
        border_color(b_stop->obj, C(0xFFFFFF));
        strcpy(buf, (mc.flags & DL_FLAG_SPINDLE_ON) ? "Stopped" : mc.mode == 1 ? "Stopped  -  laser off" : "Stopped  -  spindle off");
        bg_color(zoom_dot, C(COL_ORANGE1));
    } else {
        btn_set(b_stop, LV_SYMBOL_STOP, "STOP", COL_RED1, COL_RED2, A_ZoomStop);
        border_color(b_stop->obj, C(0xFFC8C8));
        if(mc.pct >= 0 && job_joined)
            snprintf(buf, sizeof(buf), "%d %%", mc.pct / 10);
        else if(mc.pct >= 0)
            snprintf(buf, sizeof(buf), "%d %%  -  %lu:%02lu", mc.pct / 10, job_secs / 60, job_secs % 60);
        else
            snprintf(buf, sizeof(buf), "X %.1f  Y %.1f", mc.wpos[0], mc.wpos[1]);
        bg_color(zoom_dot, C(mc.state & STATE_HOLD ? COL_ORANGE1 : COL_RING1));
    }
    b_stop->tap_on_press = true;
    btn_enable(b_stop, !hold_done || abort_ready());
    set_text(zoom_lbl, buf);

    if(zoom_back && (map_changed() || map_zoom_moved() || !last_map) && millis() - last_map >= MAP_REDRAW_MS &&
        !map_render_busy()) {
        map_view_t v;
        map_view_zoom(&v, SCR_W, SCR_H);
        if(map_render_start(zoom_back, zoom_buf, &v, true, MAP_TAG_ZOOM))
            last_map = millis();
    }
    tool_ring_move(&zoom_v, ztool_ring, 0, 0);
    crosshair_move(&zoom_v, ztool_h, ztool_v, ztool_c, 0, 0);
    zbar_update(&zbar_zoom);
}

// a finished background render: only the changed rectangle is copied to the shown buffer and drawn again
static void map_apply (lv_obj_t *canvas, uint16_t *shown, const uint16_t *back, int w, const map_area_t *a)
{
    if(a->x2 < a->x1 || a->y2 < a->y1)
        return;     // nothing changed

    for(int y = a->y1; y <= a->y2; y++)
        memcpy(shown + y * w + a->x1, back + y * w + a->x1, (a->x2 - a->x1 + 1) * 2);

    lv_area_t c, r;
    lv_obj_get_coords(canvas, &c);
    r.x1 = c.x1 + a->x1; r.y1 = c.y1 + a->y1;
    r.x2 = c.x1 + a->x2; r.y2 = c.y1 + a->y2;
    lv_image_cache_drop(lv_image_get_src(canvas));
    lv_obj_invalidate_area(canvas, &r);
}

static void map_swap (void)
{
    map_view_t v;
    map_area_t a;

    switch(map_render_done(&v, &a)) {
        case MAP_TAG_MAIN:
            map_v = v;
            map_apply(map_canvas, map_buf, map_back, map_w, &a);
            break;

        case MAP_TAG_ZOOM:
            zoom_v = v;
            map_apply(zoom_canvas, zoom_buf, zoom_back, SCR_W, &a);
            break;

        default:
            break;
    }
}

static void update_screen (void)
{
    char buf[64];
    bool idle = mc.online && mc.state == STATE_IDLE;

    switch(screen) {
        case S_Main:
            update_main();
            break;

        case S_Zoom:
            update_zoom();
            break;

        case S_Goto:
            update_goto();
            break;

        case S_Move:
            snprintf(buf, sizeof(buf), "X %.2f    Y %.2f    Z %.2f", mc.wpos[0], mc.wpos[1], mc.wpos[2]);
            set_text(move_pos, buf);
            snprintf(buf, sizeof(buf), "%g mm", step_val[cfg.step]);
            set_text(move_step_lbl, buf);
            for(int i = 0; i < N_VAL(step_val); i++)
                btn_set(b_step[i], NULL, lv_label_get_text(b_step[i]->text), i == cfg.step ? COL_GREEN1 : 0,
                         i == cfg.step ? COL_GREEN2 : 0, A_Step0 + i);
            for(int i = 0; i < n_btns; i++)
                if(btns[i].tap >= A_JogXm && btns[i].tap <= A_JogZp)
                    btn_enable(&btns[i], mc.online && (idle || (mc.state & STATE_JOG)));
            break;

        case S_Probe:
            snprintf(buf, sizeof(buf), "%.1f", cfg.plate);
            set_text(probe_plate, buf);
            snprintf(buf, sizeof(buf), "%u", probe_feed_val[cfg.probe_feed]);
            set_text(probe_feed, buf);
            set_text(probe_msg, msg);
            btn_enable(b_probe, idle && probe_seq == P_Off);
            break;

        case S_Laser:
            snprintf(buf, sizeof(buf), "%u", laser_pwr_val[cfg.laser_pwr]);
            set_text(laser_pwr, buf);
            snprintf(buf, sizeof(buf), "%u", laser_time_val[cfg.laser_time]);
            set_text(laser_time, buf);
            if(mc.msg_seq != msg_seq) {
                msg_seq = mc.msg_seq;
                strlcpy(msg, mc.msg, sizeof(msg));
            }
            set_text(laser_msg, msg);
            break;

        case S_Wifi:
            if(wifi_scanning && wifi_scan_result() != -1) {
                int n = wifi_scan_result();
                wifi_scanning = false;
                if(n <= 0) {
                    lv_dropdown_set_options(wifi_dd, *wifi_cfg.ssid ? wifi_cfg.ssid : "No network found");
                    if(n == WIFI_SCAN_ERROR)
                        banner_show("Scan failed - try again", COL_ORANGE2, 3000);
                } else {
                    // the stored network stays selected, also when it is out of reach: Save only
                    // changes the network when another one is picked in the list
                    lv_dropdown_clear_options(wifi_dd);
                    int sel = -1;
                    for(int i = 0; i < n; i++) {
                        lv_dropdown_add_option(wifi_dd, wifi_scan_ssid(i), LV_DROPDOWN_POS_LAST);
                        if(!strcmp(wifi_scan_ssid(i), wifi_cfg.ssid))
                            sel = i;
                    }
                    if(sel < 0 && *wifi_cfg.ssid) {
                        lv_dropdown_add_option(wifi_dd, wifi_cfg.ssid, 0);
                        sel = 0;
                    }
                    lv_dropdown_set_selected(wifi_dd, sel < 0 ? 0 : sel);
                }
            }
            switch(wifi_state()) {
                case Wifi_Off:        set_text(wifi_status, *wifi_cfg.ssid ? "WiFi off" : "WiFi off - enter the network"); break;
                case Wifi_Connecting:
                    if(*wifi_fail_text())
                        snprintf(buf, sizeof(buf), "Connecting... (%s)", wifi_fail_text());
                    else
                        strcpy(buf, "Connecting...");
                    set_text(wifi_status, buf);
                    break;
                case Wifi_Connected:
                    snprintf(buf, sizeof(buf), "%s  %s.local%s", wifi_ip(), wifi_host(), wifi_sender() ? "  - sender" : "");
                    set_text(wifi_status, buf);
                    break;
            }
            // paired with a bridge: its machine network is always on and not shown by name, the
            // settings here are the home network (time, firmware updates)
            if(*wifi_machine_ssid() && !wifi_update_mode_on()) {
                link_path_t lp = usb_link_path();
                wifi_state_t home = wifi_home_state();
                char h[48];
                if(!wifi_cfg.enabled)
                    strcpy(h, "off");
                else if(!*wifi_cfg.ssid)
                    strcpy(h, "on - enter it");
                else if(home == Wifi_Connected)
                    snprintf(h, sizeof(h), "%s  %s", wifi_cfg.ssid, wifi_ip());
                else if(home == Wifi_Connecting)
                    strcpy(h, "connecting...");
                else
                    strcpy(h, "on (used with USB)");
                snprintf(buf, sizeof(buf), "Link: %s    Home: %s", !mc.online ? "connecting..." : lp == Path_Usb ? "USB" :
                         lp == Path_Wifi ? "machine network" : "-", h);
                set_text(wifi_status, buf);
            }
            // btn_set() only changes what differs (no redraw of the buttons on every update)
            btn_set(b_web, NULL, wifi_web_mode() == 2 ? "Web: Control" : wifi_web_mode() == 1 ? "Web: View" : "Web: Off",
                    wifi_web_mode() == 2 ? COL_ORANGE1 : 0, wifi_web_mode() == 2 ? COL_ORANGE2 : 0, A_WebMode);
            btn_set(b_wifi_toggle, LV_SYMBOL_POWER, wifi_cfg.enabled ? "Home: On" : "Home: Off",
                    wifi_cfg.enabled ? COL_GREEN1 : 0, wifi_cfg.enabled ? COL_GREEN2 : 0, A_WifiToggle);
            break;

        case S_SetGroups:
            if(setlist.seq != setlist_seen && !setlist.loading) {
                setlist_seen = setlist.seq;
                groups_fill();
            }
            list_bar_sync(grp_list);
            break;

        case S_SetList:
            if(setlist.seq != setlist_seen && !setlist.loading) {
                setlist_seen = setlist.seq;
                settings_fill();
            }
            list_bar_sync(set_list);
            break;

        case S_Gamepad:
            update_gamepad();
            break;

        case S_SetEdit:
            if(set_verify && setlist.seq != setlist_seen && set_cur >= 0) {
                const setting_t *st = &setlist.item[set_cur];
                set_verify = false;
                if(fabsf(strtof(st->value, NULL) - strtof(edit_buf, NULL)) < 0.0005f)
                    banner_show("Saved", COL_GREEN2, 2000);
                else
                    banner_show("Not accepted", COL_RED2, 3000);
            }
            setlist_seen = setlist.seq;
            update_edit();
            break;

        case S_Sd:
            if(files.done && files.seq != files_seq) {
                files_seq = files.seq;
                sd_dirty = false;
                sd_del_mode_set(false);
                sd_fill();
            } else if(sd_dirty) {
                sd_dirty = false;
                if(files.done && files.count > 0)
                    sd_recolor();
            }

            // delete the marked files one after the other, a job or an alarm stops it
            if(sd_del_next >= 0) {
                if(!idle || (mc.state & (STATE_ALARM | STATE_ESTOP))) {
                    sd_del_next = -1;
                    banner_show("Delete stopped", COL_RED2, 3000);
                    screen_show(S_Sd);
                } else {
                    while(sd_del_next < files.count && !sd_mark[sd_del_next])
                        sd_del_next++;
                    if(sd_del_next < files.count) {
                        if(link_free() > 0) {
                            char cmd[80];
                            snprintf(cmd, sizeof(cmd), "$FD=/%s", files.name[sd_del_next]);
                            if(link_cmd(cmd)) {
                                if(!strcmp(files.name[sd_del_next], sd_sel))
                                    *sd_sel = '\0';
                                sd_del_done++;
                                sd_del_next++;
                            }
                        }
                    } else if(link_idle()) {
                        sd_del_next = -1;
                        screen_show(S_Sd);      // new file list, back to the normal mode
                    }
                }
            }

            {
                char buf[96];
                int n = sd_marked();
                if(files.count < 0)
                    strcpy(buf, "No SD card");
                else if(!files.done)
                    strcpy(buf, "Loading...");
                else if(files.count == 0)
                    strcpy(buf, "No files");
                else if(sd_del_next >= 0)
                    snprintf(buf, sizeof(buf), "Deleting %d / %d...", sd_del_done, sd_del_total);
                else if(sd_del_mode)
                    snprintf(buf, sizeof(buf), n ? "%d file%s marked" : "Tap the files to delete", n, n == 1 ? "" : "s");
                else if(*sd_sel && est_secs(sd_sel)) {
                    char e[24];
                    est_text(e, sizeof(e), est_secs(sd_sel));
                    snprintf(buf, sizeof(buf), "%s\n%s", sd_sel, e);
                } else
                    strlcpy(buf, *sd_sel ? sd_sel : files.count >= LINK_FILES_MAX ? "Tap a file\nOnly 100 files are shown, there may be more" : "Tap a file", sizeof(buf));
                set_text(sd_msg, buf);

                char del[24];
                snprintf(del, sizeof(del), "Delete (%d)", n);
                if(sd_del_mode)
                    btn_set(b_sd_run, LV_SYMBOL_TRASH, del, COL_RED1, COL_RED2, A_SdDelAsk);
                else
                    btn_set(b_sd_run, LV_SYMBOL_OK, "Load", COL_GREEN1, COL_GREEN2, A_SdRun);
                btn_set(b_sd_del, sd_del_mode ? LV_SYMBOL_CLOSE : LV_SYMBOL_TRASH, sd_del_mode ? "Cancel" : "Delete", 0, 0, A_SdDel);
                btn_enable(b_sd_del, idle && files.count > 0 && sd_del_next < 0);
            }
            list_bar_sync(sd_list);
            if(sd_del_mode)
                btn_enable(b_sd_run, idle && sd_marked() > 0 && sd_del_next < 0);
            else
                btn_enable(b_sd_run, idle && *sd_sel);
            break;

        default:
            break;
    }
}

void ui_update (void)
{
    if(!lv_obj_has_flag(fw_box, LV_OBJ_FLAG_HIDDEN))
        update_fw();

    // no connection to the controller for 1 s (online drops after 0.5 s): red message in the middle, steady (blinking
    // redrew the box and the map below it twice a second, often for hours with the machine off: video underruns).
    // grblHAL sends no status during the homing moves, so then only "Homing" for up to a minute.
    static uint32_t online_seen = 0;
    static int lost_mode = -1;
    if(mc.online)
        online_seen = millis();
    uint32_t off = millis() - online_seen;
    int mode = off <= 500 ? 0 : (mc.state & STATE_HOMING) && off < 60000 ? 1 : 2;
    if(mode != lost_mode) {
        lost_mode = mode;
        lv_obj_set_style_bg_color(lost_box, C(mode == 1 ? COL_BG2 : COL_RED2), 0);
        set_text(lost_lbl, mode == 1 ? LV_SYMBOL_HOME "  Homing ..." : LV_SYMBOL_WARNING "  No connection to the machine");
    }
    show(lost_box, mode != 0);

    // job: from leaving idle into a cycle until idle again (holds included)
    bool job = !!(mc.state & (STATE_CYCLE | STATE_HOLD | STATE_TOOL_CHANGE));
    bool alarm = mc.online && (mc.state & (STATE_ALARM | STATE_ESTOP));
    static bool was_alarm = false;

    // beeps: three on an alarm, two when a job of at least 10 s has finished
    if(alarm && !was_alarm)
        beep(3);
    else if(!job && job_mode && !alarm && job_secs >= 10)
        beep(2, 150, 120);
    was_alarm = alarm;

    // idle_seen: the machine was idle on this connection, so a job now has just started
    static bool idle_seen = false;
    static uint32_t run_last = 0;
    uint32_t run_now = millis();
    if(job && !job_mode) {
        job_t0 = run_now;
        job_run_ms = 0;
        job_joined = !idle_seen;
        job_pct0 = job_joined ? mc.pct : 0;
    }
    if(job) {
        job_secs = (run_now - job_t0) / 1000;
        if(job_pct0 < 0 && mc.pct >= 0)
            job_pct0 = mc.pct;
        if(job_mode && !(mc.state & (STATE_HOLD | STATE_TOOL_CHANGE)))
            job_run_ms += run_now - run_last;
    }
    run_last = run_now;
    if(!mc.online)
        idle_seen = false;
    else if(mc.state == STATE_IDLE)
        idle_seen = true;
    job_mode = job;

    // forced unlock: the reset has cleared the homing lock, now unlock
    if(unlock_pending && !(mc.state & STATE_ALARM))
        unlock_pending = false;
    else if(unlock_pending && !(mc.flags & DL_FLAG_BLOCKING) && mc.alarm != ALARM_HOMING_REQUIRED && link_cmd("$X"))
        unlock_pending = false;

    // the zoom view follows a job that starts, the menus go back to the main screen
    if(job && last_state == STATE_IDLE && screen != S_Main && screen != S_Zoom)
        screen_show(S_Main);
    last_state = mc.state;

    // errors from the controller and command lines it did not accept
    if(mc.err_seq != err_seen) {
        char buf[96];
        err_seen = mc.err_seq;
        if(mc.err_job) {
            job_error = true;
            snprintf(buf, sizeof(buf), "Job stopped: error %u %s - press Reset", mc.err_code, error_text(mc.err_code));
            banner_show(buf, COL_RED2, 0);
        } else {
            snprintf(buf, sizeof(buf), "Error %u %s", mc.err_code, error_text(mc.err_code));
            banner_show(buf, COL_RED2, 4000);
        }
        beep(3);
    }
    if(mc.refused_seq != refused_seen) {
        char buf[96];
        refused_seen = mc.refused_seq;
        snprintf(buf, sizeof(buf), "Not accepted: %s", mc.refused);
        banner_show(buf, COL_ORANGE2, 4000);
        beep(3);
    }
    if(banner_until && (int32_t)(millis() - banner_until) >= 0) {
        banner_until = 0;
        banner_hide();
    }
    if(job && job_error) {      // a new job runs, the reset has happened
        job_error = false;
        banner_hide();
    }

    if(pending_screen >= 0) {
        screen_show((screen_t)pending_screen);
        pending_screen = -1;
    }

    map_record();
    stop_poll();
    probe_poll();
    mode_poll();
    save_poll();
    jog_step_poll();
    update_topbar();
    map_swap();
    update_screen();
}

// touch lock: only the buttons that stop the machine still take a touch (Hold, Stop / Reset, zoom STOP)
static bool lock_exempt (int action)
{
    return action == A_Hold || action == A_Reset || action == A_ZoomStop;
}

static bool touch_allow (lv_point_t p)
{
    if(!touch_locked || idle_dimmed())     // dimmed: the touch only wakes
        return true;

    lv_obj_t *o = lv_indev_search_obj(lv_layer_top(), &p);
    if(o == NULL)
        o = lv_indev_search_obj(lv_screen_active(), &p);
    for(; o; o = lv_obj_get_parent(o))
        for(int i = 0; i < n_btns; i++)
            if(btns[i].obj == o && (lock_exempt(btns[i].tap) || lock_exempt(btns[i].hold)))
                return true;

    banner_show(LV_SYMBOL_EYE_CLOSE "  Touch locked - press the knob to unlock", COL_ORANGE2, 2000);
    return false;
}

void ui_touch_lock_toggle (void)
{
    touch_locked = !touch_locked;
    if(touch_locked) {
        beep(2, 40, 60);
        banner_show(LV_SYMBOL_EYE_CLOSE "  Touch locked - Hold and Stop still work", COL_ORANGE2, 2000);
    } else {
        beep(1, 150, 0);
        banner_show("Touch unlocked", COL_GREEN2, 1500);
    }
}

void ui_init (void)
{
    prefs.begin("ui", false);
    if(prefs.isKey("cfg") && prefs.getBytesLength("cfg") == sizeof(cfg))
        prefs.getBytes("cfg", &cfg, sizeof(cfg));
    tool_d = tool_d_user = constrain(prefs.getFloat("tool_d", 6.0f), 0.0f, 25.0f);
    tool_neg = prefs.getUChar("tool_neg", 3) & 3;
    cfg.step = min<uint8_t>(cfg.step, N_VAL(step_val) - 1);
    cfg.probe_feed = min<uint8_t>(cfg.probe_feed, N_VAL(probe_feed_val) - 1);
    cfg.laser_pwr = min<uint8_t>(cfg.laser_pwr, N_VAL(laser_pwr_val) - 1);
    cfg.laser_time = min<uint8_t>(cfg.laser_time, N_VAL(laser_time_val) - 1);
    goto_order = min<uint8_t>(prefs.getUChar("gorder", 0), GOTO_ORDERS - 1);
    goto_mach = prefs.getBool("gmach", false);

    lv_obj_t *root = lv_screen_active();
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(root, C(COL_BG2), 0);
    background();

    for(int i = 0; i < S_Count; i++)
        scr_obj[i] = box(root, 0, 0, SCR_W, SCR_H);

    build_main(scr_obj[S_Main]);
    build_zoom(scr_obj[S_Zoom]);
    build_menu(scr_obj[S_Menu]);
    build_move(scr_obj[S_Move]);
    build_goto(scr_obj[S_Goto]);
    build_probe(scr_obj[S_Probe]);
    build_laser(scr_obj[S_Laser]);
    build_sd(scr_obj[S_Sd]);
    build_settings(scr_obj[S_SetGroups], scr_obj[S_SetList], scr_obj[S_SetEdit]);
    build_wifi(scr_obj[S_Wifi]);
    build_gamepad(scr_obj[S_Gamepad]);
    build_topbar(root);
    build_fw(root);
    build_banner(root);
    touch_set_filter(touch_allow);

    // on top of everything, touches go through
    lost_box = box(root, (SCR_W - 640) / 2, (SCR_H - 120) / 2, 640, 120);
    lv_obj_set_style_radius(lost_box, 20, 0);
    lv_obj_set_style_bg_opa(lost_box, 235, 0);
    lv_obj_remove_flag(lost_box, LV_OBJ_FLAG_CLICKABLE);
    lost_lbl = label(lost_box, &lv_font_montserrat_32, COL_TEXT, "");
    lv_obj_center(lost_lbl);
    show(lost_box, false);

    map_init();
    layout_main();
    screen_show(S_Main);
    ui_update();
}
