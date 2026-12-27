/*
  display_link.c - serial link to an ESP32-S3 touch display for grblHAL

  Part of grblHAL-Plugin-Display, https://github.com/Steppge/grblHAL-Plugin-Display

  Copyright (c) 2026 Steppge

  This program is free software: you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by
  the Free Software Foundation, either version 3 of the License, or
  (at your option) any later version.

  This program is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
  GNU General Public License for more details.

  You should have received a copy of the GNU General Public License
  along with this program.  If not, see <http://www.gnu.org/licenses/>.

  v0.1 - machine status to the display, realtime commands and command lines from it,
         SD card file list, laser test pulse, G-code preview, settings, error reports,
         sender (LightBurn) over WiFi on a second UART.
  v1.0 - gamepad button learn mode (>GL, $GK), released together with the display firmware 1.0
         (web interface, firmware update in the browser).
  v1.1 - pairing a gamepad controller from the display (>GP, $GS).
  v1.2 - $BRIDGE: firmware update of the Octopus-Bridge with bridge.bin from the SD card; a repeated
         command line (same id) is acknowledged but not run twice; command lines up to 127 characters.

  Firmware update of the Octopus-Bridge (ESP32-S3 between display and controller, bridge 0.4 or newer):
  $BRIDGE sends /bridge.bin from the SD card over the display link UART in blocks of DL_FW_BLOCK bytes,
  each one acknowledged by the bridge. Only while idle or in an alarm; no status lines meanwhile.

    $FW,<size>,<crc32 hex>*<hh>   start, then the image          >FA,<1|0>*<hh>   ready / refused
                                                                 >FK,<bytes>*<hh> block written
                                                                 >FD,<1|0>*<hh>   done (the bridge restarts) / failed

  An ESP32-S3 with an MKS TS35 (see esp32s3/) is connected to a serial port of the controller
  board (DISPLAY_LINK_STREAM; BTT Octopus Pro: USART2 = PD5 TX2 / PD6 RX2 header next to USB-C, stream instance 1).
  Lines in both directions end with an XOR checksum over the text between the start
  character and '*'.

  Controller to display, every DL_PERIOD_MS:

    $DS,<seq>,<state>,<alarm>,<flags>,<wx>,<wy>,<wz>,<mx>,<my>,<mz>,<feed>,<s>,<ovf>,<ovr>,<ovs>,<pct>,<mode>,<wcs>*<hh>

      state   grblHAL system state bits (hex), alarm: alarm code
      flags   (hex) DL_FLAG_xxx below
      w, m    work and machine position (mm), feed: current feed rate, s: programmed spindle speed/power
      ov      feed, rapid and spindle override (%), pct: SD job progress in 0.1 %, -1 = no SD job
      mode    $32 (0 spindle, 1 laser, 2 lathe), wcs: 0 = G54 ... 5 = G59

  and once a second the machine size, the work envelope (valid once homed, else all 0) and the
  name of the running SD job:

    $DI,<x travel>,<y travel>,<z travel>,<x min>,<y min>,<x max>,<y max>,<z min>,<s max>*<hh>
    $DN,<file name>*<hh>

  Answers and messages:

    $FL,<file name>*<hh>    one per G-code file on the SD card, after >FL
    $FE,<count>*<hh>        end of the file list (-1: no SD card)
    $MS,<text>*<hh>         message for the user, e.g. the result of a laser test pulse

  Display to controller:

    >RT,<hex>*<hh>          realtime command, e.g. 18 = reset, 21 = feed hold, 7E = cycle start
    >GC,<id>,<line>*<hh>    command line ($X, $H, $J=..., G-code), answered with
    $AK,<id>,<1|0>*<hh>     1 = queued, 0 = busy or refused, the display sends it again later
    >FL*<hh>                list the G-code files on the SD card
    >LF,<power %>,<ms>*<hh> laser test pulse, only when idle with the spindle/laser off
    >PV,<file name>*<hh>    preview of a G-code file on the SD card (only when idle), answered with
    $PB,<x0>,<y0>,<x1>,<y1>,<w>,<h>[,<z0>,<z1>]*<hh>   bounds of the burned/cut moves (work coordinates,
                                            mm) and bitmap size, w a multiple of 8; Z range of the cutting
                                            moves only when the file moves Z
    $PR,<row>,<hex>*<hh>    bitmap row (row 0 = top = y1), MSB first
    $PH,<x0>,<y0>,<x1>,<y1>,<w>,<h>,<d>*<hh>   depth map of CNC files (DISPLAY_PREVIEW_3D) after the bitmap
                                            rows: bounds incl. the tool radius, size, largest tool
                                            diameter of the tool list (0: none)
    $PZ,<row>,<x>,<hex>*<hh>  depth map row from pixel x, one hex digit per pixel: 0 = not cut,
                                            1 = z1 ... 15 = z0 (deepest)
    $PE,<rows>*<hh>         end, 0 = nothing burned/cut, -1 = not possible (busy, no file)
    >SL*<hh>                all settings (as $$), answered one per line with
    $SV|<id>|<group>|<editable>|<datatype>|<value>|<unit>|<min>|<max>|<name>|<format>*<hh>
    $SE,<count>*<hh>        end of the settings list
    >SR,<id>*<hh>           one setting again (after it was changed with a $<id>=<value> command line)
    >HB*<hh>                heartbeat of the display, every 500 ms
    >TC,<1|0>*<hh>          a sender (LightBurn) has connected to / disconnected from the display over WiFi:
                            the second UART (DISPLAY_LINK_SENDER_STREAM) becomes / stops being the active
                            stream. A job running when the connection is lost is held, the laser switched off.
    >GL,<1|0>*<hh>          gamepad plugin: start/end its learn mode, the next button pressed on the controller
                            is reported instead of acting on it. The display assigns it with $450-$457.
    $GK,<button>*<hh>       the button pressed (setting value of the gamepad plugin), -1 = no gamepad
    >GP,<cmd>*<hh>          gamepad plugin: 1 open the pairing window of its ESP32 (60 s), 0 close it,
                            2 clear its allow list (forget all controllers), answered with $GS
    $GS,<flags>,<pair>,<step>*<hh> gamepad state, on changes and once a second: flags (hex) 1 = gamepad plugin,
                            2 = ESP32 link, 4 = controller connected, 8 = pairing window open, 10 = jog enable on;
                            pair: seconds left in the pairing window; step: jog step 0..4 (0.01/0.05/0.1/1/10 mm)
    >JS,<step>*<hh>         jog step of the display (0..4), the gamepad D-pad uses it, Share cycles it

  Errors (status codes) of commands and SD jobs:

    $ER,<code>,<sd job>*<hh>   sd job = 1: an SD job was running and has been ended by the error

  Enabled with DISPLAY_LINK_ENABLE in my_machine.h, started from my_plugin_init() in my_plugin.c.
  Optional in my_machine.h: DISPLAY_LINK_STREAM (serial stream instance, default 1), DISPLAY_LINK_BAUD (115200),
  DISPLAY_LINK_SENDER_STREAM (UART for a sender over WiFi, default 2, 255 = none), DISPLAY_LINK_SENDER_BAUD (921600).
  Only grblHAL core APIs are used, so the plugin is not tied to the STM32F4 driver.
*/

#include "driver.h"

#if DISPLAY_LINK_ENABLE

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "grbl/hal.h"
#include "grbl/report.h"
#include "grbl/protocol.h"
#include "grbl/state_machine.h"
#include "grbl/system.h"
#include "grbl/gcode.h"
#include "grbl/stepper.h"
#include "grbl/spindle_control.h"
#include "grbl/stream.h"
#include "grbl/settings.h"
#include "grbl/planner.h"

#if SDCARD_ENABLE
#include <strings.h>
#include "grbl/vfs.h"
#include "sdcard/sdcard.h"
#include "sdcard/fs_stream.h"
#endif

#define DL_VERSION "1.2"

#ifndef DISPLAY_LINK_STREAM
#define DISPLAY_LINK_STREAM     1
#endif
#ifndef DISPLAY_LINK_BAUD
#define DISPLAY_LINK_BAUD  115200
#endif
#ifndef DISPLAY_LINK_SENDER_STREAM
#define DISPLAY_LINK_SENDER_STREAM  2   // second UART for a sender (LightBurn) over WiFi, 255 = none
#endif
#ifndef DISPLAY_LINK_SENDER_BAUD
#define DISPLAY_LINK_SENDER_BAUD 921600
#endif
#define DL_PERIOD_MS          100   // status line interval
#define DL_INFO_MS           1000   // machine size and job name interval
#define DL_TIMEOUT_MS        1000   // no valid line for this long = display not connected
#define DL_REPEAT_MS         5000   // a command line with the id of the last accepted one is a repeat this long

#define DL_FLAG_BLOCKING     0x01   // critical alarm (hard limit, e-stop) waits for a reset
#define DL_FLAG_HOLD_DONE    0x02   // feed hold has come to a stop
#define DL_FLAG_SPINDLE_ON   0x04
#define DL_FLAG_LIMIT_ON     0x08   // a limit switch is engaged and strict mode refuses $X
#define DL_FLAG_HOMING_LOCK  0x10   // alarm: homing required
#define DL_FLAG_FORCE_UNLOCK 0x20   // homing lock may be overridden ($22 override locks)
#define DL_FLAG_SD_JOB       0x40   // job runs from the SD card
#define DL_FLAG_PROBE_ON     0x80   // probe input triggered
#define DL_FLAG_PROBE_OK    0x100   // the last probe move made contact
#define DL_FLAG_LASER_TEST  0x200   // a laser test pulse is running

#define DL_FILES_MAX          100
#define DL_PULSE_MAX_MS      2000

static const io_stream_t *dl_stream = NULL;
static on_execute_realtime_ptr on_execute_realtime;
static on_state_change_ptr on_state_change;

// Gamepad plugin (optional): learning a button for the button assignment on the display.
// gamepad_plugin.c provides the real functions.
__attribute__((weak)) bool gamepad_learn (bool on)
{
    return false;
}

__attribute__((weak)) int8_t gamepad_learned (void)
{
    return -1;
}

// Pairing a controller and the gamepad state (flags as in gamepad_plugin.c, 0 = no gamepad plugin).
__attribute__((weak)) bool gamepad_pair (uint8_t cmd)
{
    return false;
}

__attribute__((weak)) uint8_t gamepad_status (uint8_t *pair_left)
{
    *pair_left = 0;

    return 0;
}

static void send_line (const char *body);

// Jog step shared by the display and the gamepad D-pad (Share cycles it), replaces the weak versions of the
// gamepad plugin; the TS35 display (tft_display.c) has its own
static const float jog_step_val[] = { 0.01f, 0.05f, 0.1f, 1.0f, 10.0f };
static uint8_t jog_step = 3;

#if !TFT_DISPLAY_ENABLE
float tft_move_step_mm (void)
{
    return jog_step_val[jog_step];
}

float tft_move_step_next (void)
{
    jog_step = (jog_step + 1) % (sizeof(jog_step_val) / sizeof(jog_step_val[0]));

    return jog_step_val[jog_step];
}
#endif

// $GS on changes and once a second (force)
static void gamepad_report (bool force)
{
    static uint8_t last_flags = 0xFF, last_left = 0xFF, last_step = 0xFF;
    uint8_t left, flags = gamepad_status(&left);

    if(force || flags != last_flags || left != last_left || jog_step != last_step) {
        char body[20];
        last_flags = flags;
        last_left = left;
        last_step = jog_step;
        snprintf(body, sizeof(body), "GS,%X,%u,%u", flags, left, jog_step);
        send_line(body);
    }
}
static on_report_options_ptr on_report_options;
static uint32_t last_rx = 0, last_status = 0, last_info = 0;
static uint16_t seq = 0;
static bool pulse_on = false;
static uint32_t pulse_start = 0, pulse_ms = 0;

// All received characters go into the input buffer, none is a realtime command.
static bool dl_rx_char (const uint8_t c)
{
    return false;
}

static void send_line (const char *body)
{
    char line[200];
    uint8_t sum = 0;

    for(const char *p = body; *p; p++)
        sum ^= (uint8_t)*p;

    snprintf(line, sizeof(line), "$%s*%02X\n", body, sum);
    dl_stream->write(line);
}

// ------------------------------------------------------------------------
// SD card file list and laser test pulse
// ------------------------------------------------------------------------

#if SDCARD_ENABLE

static bool file_name_ok (const char *name)
{
    static const char *const types[] = { "nc", "ngc", "ncc", "gcode", "gc", "tap", "txt", "cnc", "" };
    const char *ext = strrchr(name, '.');

    if(ext == NULL || strlen(name) > 60 || strpbrk(name, "?~!*,"))
        return false;

    ext++;
    for(uint_fast8_t i = 0; *types[i]; i++) {
        if(!strcasecmp(ext, types[i]))
            return true;
    }

    return false;
}

static void send_file_list (void)
{
    char body[80];
    int count = -1;
    vfs_dir_t *dir;
    vfs_dirent_t *dirent;

    // the card may be mounted on demand only, sdcard_getfs() mounts it
    if(sdcard_getfs() && (dir = vfs_opendir("/"))) {
        count = 0;
        while((dirent = vfs_readdir(dir)) && count < DL_FILES_MAX) {
            if(!dirent->st_mode.directory && file_name_ok(dirent->name)) {
                snprintf(body, sizeof(body), "FL,%s", dirent->name);
                send_line(body);
                count++;
            }
        }
        vfs_closedir(dir);
    }

    snprintf(body, sizeof(body), "FE,%d", count);
    send_line(body);
}

#else

static void send_file_list (void)
{
    send_line("FE,-1");
}

#endif

static void message (const char *text)
{
    char body[64];

    snprintf(body, sizeof(body), "MS,%s", text);
    send_line(body);
}

static void pulse_stop (void)
{
    spindle_ptrs_t *sp = spindle_get(0);

    if(sp)
        sp->set_state(sp, (spindle_state_t){0}, 0.0f);

    pulse_on = false;
}

static void pulse_start_cmd (char *args)
{
    char text[48];
    unsigned pct = 0, ms = 0;
    spindle_ptrs_t *sp = spindle_get(0);

    if(sscanf(args, "%u,%u", &pct, &ms) != 2 || pct > 100 || ms == 0 || ms > DL_PULSE_MAX_MS) {
        message("Invalid pulse");
        return;
    }

    if(state_get() != STATE_IDLE || sp == NULL || spindle_is_on() || pulse_on) {
        message("Laser busy");
        return;
    }

    spindle_state_t on = {0};
    on.on = On;

    sp->set_state(sp, on, sp->rpm_max * (float)pct / 100.0f);
    pulse_start = hal.get_elapsed_ticks();
    pulse_ms = ms;
    pulse_on = true;

    snprintf(text, sizeof(text), "Fired %u ms at %u %%", ms, pct);
    message(text);
}

static void pulse_poll (sys_state_t state)
{
    if(pulse_on && (hal.get_elapsed_ticks() - pulse_start >= pulse_ms || state != STATE_IDLE))
        pulse_stop();
}

// ------------------------------------------------------------------------
// G-code preview: the file is read twice while idle, a few hundred bytes per call of the
// realtime handler. Pass 1 finds the bounds of the moves with the laser/spindle on, pass 2
// draws them into a 1 bit bitmap, which is then sent row by row.
// ------------------------------------------------------------------------

#if SDCARD_ENABLE

#define PV_W_MAX        240         // bitmap size, the job is scaled to fit
#define PV_H_MAX        160
#define PV_BYTES_CALL   384         // file bytes read per realtime call
#define PV_ROWS_CALL      2         // bitmap rows sent per realtime call
#define PV_ARC_DEG     10.0f        // arcs are drawn as chords of this angle

// Depth map for the 3D view of CNC files (files that move Z): per pixel the deepest cut in 15 steps,
// widened by the tool diameter from the tool list in the file ("(T1 D=6 ...)", as Fusion 360 writes it),
// without one only the tool center. 0: no depth map, the preview is as before.
#ifndef DISPLAY_PREVIEW_3D
#define DISPLAY_PREVIEW_3D  1
#endif
#define PV_TOOLS         32         // tool numbers 0-31 from the tool list
#define PV_CMT           48         // comment characters kept for the tool list

typedef enum { Pv_Off, Pv_Bounds, Pv_Draw, Pv_Send, Pv_SendDepth } pv_phase_t;

static bool pv_number (char **p, float *v);

static struct {
    pv_phase_t phase;
    vfs_file_t *file;
    char line[128];
    uint8_t len;
    bool comment;
    // modal state of the parser
    float x, y, z, scale;
    bool absolute, laser, inch, z_seen;
    uint8_t motion;
    float s, feed;
    // result
    bool any, any_z;
    float x0, y0, x1, y1, z0, z1;
    uint16_t w, h, row;
    uint8_t bits[PV_W_MAX / 8 * PV_H_MAX];
#if DISPLAY_PREVIEW_3D
    // tool list from the comments, diameter of the tool in use (0: unknown, the center is drawn)
    char cmt[PV_CMT];
    uint8_t cmt_len, tools;
    float tool_d[PV_TOOLS], tool_one, d;
    // depth map: 4 bits per pixel, 0 = not cut, 1 = z1 ... 15 = z0; row 0 = top (hy1)
    float hx0, hy0, hx1, hy1, hscale, dmax;
    uint16_t hw, hh;
    int16_t last_cx, last_cy;
    uint8_t last_lvl;
    uint8_t depth[PV_W_MAX / 2 * PV_H_MAX];
#endif
} pv;

// Job time estimate, made in the bounds pass of the preview: the estimated time at the end of the file lines,
// sampled every <step> lines (the step doubles when the table is full). During the job of the same file the
// progress comes from the line being executed (Ln of the current planner block), weighted by these times,
// instead of the read position: grblHAL reads up to the size of the planner buffer ahead, a small file is
// read completely within seconds. The display corrects the time left with the real elapsed time.
#define EST_TBL     256

static struct {
    bool valid, bad;
    char name[64];
    size_t bytes;           // file size, to recognise the file of the job
    uint32_t line, step, n; // line being read (1 = first), table step, entries used
    uint32_t cur;           // line executed during the job, 0 = not known yet
    uint32_t cur_t0;        // ms tick when that line started
    float t, total;         // estimated seconds so far, for the whole file
    char prev;              // line end character before, CR LF counts as one line end (like fs_stream.c)
    float tbl[EST_TBL];     // tbl[k]: estimated seconds at the end of line k * step
} est;

static void est_line_end (void)
{
    if(est.line % est.step == 0) {
        uint32_t k = est.line / est.step;
        while(k >= EST_TBL) {           // full: keep every second entry
            for(uint32_t i = 0; i < EST_TBL / 2; i++)
                est.tbl[i] = est.tbl[i * 2];
            est.n = (est.n + 1) / 2;
            est.step *= 2;
            if(est.line % est.step) {
                est.line++;
                return;
            }
            k = est.line / est.step;
        }
        while(est.n < k) {              // lines skipped by N words: no time
            est.tbl[est.n] = est.tbl[est.n - 1];
            est.n++;
        }
        est.tbl[k] = est.t;
        if(est.n <= k)
            est.n = k + 1;
    }
    est.line++;
}

// estimated seconds of the lines before line <line>
static float est_done (uint32_t line)
{
    if(line <= 1 || est.n == 0)
        return 0.0f;

    float f = (float)(line - 1) / est.step;
    uint32_t i = (uint32_t)f;

    if(i + 1 >= est.n)
        return est.tbl[est.n - 1];

    return est.tbl[i] + (est.tbl[i + 1] - est.tbl[i]) * (f - i);
}

// time of a move: feed moves at F, each axis not faster than its max rate; rapids at the max rates
static void est_move (float dx, float dy, float dz, float len, bool rapid)
{
    float t = 0.0f, d[3] = { dx, dy, dz };

    for(uint_fast8_t i = 0; i < 3; i++) {
        if(settings.axis[i].max_rate > 0.0f)
            t = fmaxf(t, fabsf(d[i]) / settings.axis[i].max_rate);
    }
    if(!rapid && pv.feed > 0.0f)
        t = fmaxf(t, len / pv.feed);

    est.t += t * 60.0f;
}

static void pv_reset_parser (void)
{
    pv.x = pv.y = pv.z = 0.0f;
    pv.z_seen = false;
    pv.absolute = true;
    pv.laser = pv.inch = false;
    pv.motion = 0;
    pv.s = pv.feed = 0.0f;
    pv.len = 0;
    pv.comment = false;
#if DISPLAY_PREVIEW_3D
    pv.cmt_len = 0;
    pv.d = pv.tools == 1 ? pv.tool_one : 0.0f;  // one tool in the list: that one, also without a T word
    pv.last_cx = -1;
#endif
}

static void pv_stop (int result)
{
    char body[32];

    if(pv.file)
        vfs_close(pv.file);
    pv.file = NULL;
    pv.phase = Pv_Off;

    if(result >= 0 && est.valid)    // with the estimated job time in seconds
        snprintf(body, sizeof(body), "PE,%d,%lu", result, (unsigned long)(est.total + 0.5f));
    else
        snprintf(body, sizeof(body), "PE,%d", result);
    send_line(body);
}

static void pv_point (float x, float y)
{
    if(pv.phase == Pv_Bounds) {
        if(!pv.any) {
            pv.x0 = pv.x1 = x;
            pv.y0 = pv.y1 = y;
            pv.any = true;
        } else {
            if(x < pv.x0) pv.x0 = x;
            if(x > pv.x1) pv.x1 = x;
            if(y < pv.y0) pv.y0 = y;
            if(y > pv.y1) pv.y1 = y;
        }
    } else {
        int px = (int)((x - pv.x0) * pv.scale), py = (int)((pv.y1 - y) * pv.scale);    // row 0 = top
        if(px >= 0 && py >= 0 && px < pv.w && py < pv.h)
            pv.bits[py * (pv.w / 8) + px / 8] |= 0x80 >> (px & 7);
    }
}

#if DISPLAY_PREVIEW_3D

// the tool at x, y with its tip at z: the deeper level wins
static void pv_depth (float x, float y, float z)
{
    if(!pv.any_z || !pv.hw)
        return;

    int lvl = pv.z1 > pv.z0 ? 1 + (int)lroundf((pv.z1 - z) / (pv.z1 - pv.z0) * 14.0f) : 15;
    lvl = lvl < 1 ? 1 : (lvl > 15 ? 15 : lvl);
    int cx = (int)((x - pv.hx0) * pv.hscale), cy = (int)((pv.hy1 - y) * pv.hscale);
    if(cx == pv.last_cx && cy == pv.last_cy && lvl == pv.last_lvl)
        return;         // same spot as the last stamp
    pv.last_cx = cx;
    pv.last_cy = cy;
    pv.last_lvl = lvl;

    int r = (int)(pv.d * 0.5f * pv.hscale + 0.5f), r2 = r * r + r;
    for(int dy = -r; dy <= r; dy++) {
        int py = cy + dy;
        if(py < 0 || py >= pv.hh)
            continue;
        for(int dx = -r; dx <= r; dx++) {
            int px = cx + dx;
            if(px < 0 || px >= pv.hw || dx * dx + dy * dy > r2)
                continue;
            uint8_t *b = &pv.depth[(py * pv.hw + px) >> 1];
            int shift = px & 1 ? 0 : 4;
            if(((*b >> shift) & 0x0F) < lvl)
                *b = (*b & (0xF0 >> shift)) | (lvl << shift);
        }
    }
}

// tool list line "T1 D=6 CR=0 - ZMIN=-22.5 - flat end mill" (upper case)
static void pv_comment (void)
{
    char *p = pv.cmt;
    float t, v;

    pv.cmt[pv.cmt_len] = '\0';
    pv.cmt_len = 0;
    while(*p == ' ')
        p++;
    if(*p++ != 'T' || !pv_number(&p, &t) || (p = strstr(p, "D=")) == NULL)
        return;
    p += 2;
    if(pv_number(&p, &v) && v > 0.0f && t >= 0.0f && t < PV_TOOLS && pv.tool_d[(int)t] == 0.0f) {
        pv.tool_d[(int)t] = v;
        pv.tool_one = v;
        pv.tools++;
    }
}

#endif

static void pv_segment (float xa, float ya, float za, float xb, float yb, float zb)
{
    if(pv.phase == Pv_Bounds) {
        pv_point(xa, ya);
        pv_point(xb, yb);
    } else {
        float dx = xb - xa, dy = yb - ya;
#if DISPLAY_PREVIEW_3D
        int n = (int)(fmaxf(fabsf(dx), fabsf(dy)) * fmaxf(pv.scale, pv.hscale)) + 1;
        for(int i = 0; i <= n; i++) {
            pv_point(xa + dx * i / n, ya + dy * i / n);
            pv_depth(xa + dx * i / n, ya + dy * i / n, za + (zb - za) * i / n);
        }
#else
        (void)za; (void)zb;
        int n = (int)(fmaxf(fabsf(dx), fabsf(dy)) * pv.scale) + 1;
        for(int i = 0; i <= n; i++)
            pv_point(xa + dx * i / n, ya + dy * i / n);
#endif
    }
}

// Reads a decimal number. strtof() is not used: it would read "G0X10" as the hex number 0X10.
static bool pv_number (char **p, float *v)
{
    char *s = *p;
    bool neg = false, digits = false;
    float val = 0.0f, frac = 0.1f;

    if(*s == '-' || *s == '+')
        neg = *s++ == '-';

    while(*s >= '0' && *s <= '9') {
        val = val * 10.0f + (*s++ - '0');
        digits = true;
    }

    if(*s == '.') {
        s++;
        while(*s >= '0' && *s <= '9') {
            val += (*s++ - '0') * frac;
            frac *= 0.1f;
            digits = true;
        }
    }

    if(digits) {
        *v = neg ? -val : val;
        *p = s;
    }

    return digits;
}

static void pv_execute (void)
{
    char *p = pv.line;
    float x = pv.x, y = pv.y, z = pv.z, i = 0.0f, j = 0.0f, f = pv.inch ? 25.4f : 1.0f, dwell_p = 0.0f;
    bool has_xy = false, has_z = false, dwell = false;

    if(*p == '[' || *p == '#' || *p == 'O')     // expressions, parameters and subroutines are not followed
        return;

    while(*p) {
        char letter = *p++;
        float v;

        if(!pv_number(&p, &v))
            continue;

        switch(letter) {
            case 'G':
                switch((int)(v * 10.0f + 0.5f)) {
                    case 0: case 10: case 20: case 30: pv.motion = (uint8_t)v; break;
                    case 40: dwell = true; break;
                    case 200: pv.inch = true; f = 25.4f; break;
                    case 210: pv.inch = false; f = 1.0f; break;
                    case 900: pv.absolute = true; break;
                    case 910: pv.absolute = false; break;
                }
                break;
            case 'M':
                if(v == 3.0f || v == 4.0f)
                    pv.laser = true;
                else if(v == 5.0f || v == 2.0f || v == 30.0f)
                    pv.laser = false;
                break;
            case 'S': pv.s = v; break;
            case 'F': pv.feed = v * f; break;
            case 'P': dwell_p = v; break;
            case 'N':
                if(pv.phase == Pv_Bounds && v >= 0.0f) {
                    if((uint32_t)v < est.line)
                        est.bad = true;     // numbers going back: no estimate
                    else
                        est.line = (uint32_t)v;
                }
                break;
            case 'X': x = pv.absolute ? v * f : pv.x + v * f; has_xy = true; break;
            case 'Y': y = pv.absolute ? v * f : pv.y + v * f; has_xy = true; break;
            case 'Z': z = pv.absolute ? v * f : pv.z + v * f; has_z = true; pv.z_seen = true; break;
            case 'I': i = v * f; break;
            case 'J': j = v * f; break;
#if DISPLAY_PREVIEW_3D
            case 'T': pv.d = v >= 0.0f && v < PV_TOOLS ? pv.tool_d[(int)v] : 0.0f; break;
#endif
        }
    }

    // Z range: end points of cutting moves (plunges included), rapids to the safe height do not count
    if((has_xy || has_z) && pv.z_seen && pv.phase == Pv_Bounds && pv.motion && pv.laser && pv.s > 0.0f) {
        if(!pv.any_z) {
            pv.z0 = pv.z1 = z;
            pv.any_z = true;
        } else {
            if(z < pv.z0) pv.z0 = z;
            if(z > pv.z1) pv.z1 = z;
        }
    }
    if(pv.phase == Pv_Bounds) {
        if(dwell)
            est.t += dwell_p;           // seconds
        else if(has_xy || has_z) {
            float dx = x - pv.x, dy = y - pv.y, dz = z - pv.z, len = sqrtf(dx * dx + dy * dy + dz * dz);
            if((pv.motion == 2 || pv.motion == 3) && has_xy) {
                float cx = pv.x + i, cy = pv.y + j, r = hypotf(i, j);
                float a0 = atan2f(pv.y - cy, pv.x - cx), a1 = atan2f(y - cy, x - cx);
                if(pv.motion == 2 && a1 >= a0) a1 -= 2.0f * M_PI;
                if(pv.motion == 3 && a1 <= a0) a1 += 2.0f * M_PI;
                float arc = r * fabsf(a1 - a0);
                len = sqrtf(arc * arc + dz * dz);
            }
            est_move(dx, dy, dz, len, pv.motion == 0);
        }
    }

    float za = pv.z;
    pv.z = z;

    if(!has_xy) {
#if DISPLAY_PREVIEW_3D
        if(has_z && pv.phase == Pv_Draw && pv.motion && pv.laser && pv.s > 0.0f)
            pv_depth(x, y, z);      // plunge
#endif
        return;
    }

    if(pv.motion && pv.laser && pv.s > 0.0f) {
        if(pv.motion == 1)
            pv_segment(pv.x, pv.y, za, x, y, z);
        else {
            // arc around the center (I, J relative to the start), drawn as chords
            float cx = pv.x + i, cy = pv.y + j, r = hypotf(i, j);
            float a0 = atan2f(pv.y - cy, pv.x - cx), a1 = atan2f(y - cy, x - cx);
            if(pv.motion == 2 && a1 >= a0) a1 -= 2.0f * M_PI;   // clockwise
            if(pv.motion == 3 && a1 <= a0) a1 += 2.0f * M_PI;   // counterclockwise
            int n = (int)(fabsf(a1 - a0) * 180.0f / M_PI / PV_ARC_DEG) + 1;
            float xa = pv.x, ya = pv.y, zc = za;
            for(int k = 1; k <= n; k++) {
                float a = a0 + (a1 - a0) * k / n;
                float xb = k == n ? x : cx + r * cosf(a), yb = k == n ? y : cy + r * sinf(a);
                float zn = za + (z - za) * k / n;   // helix
                pv_segment(xa, ya, zc, xb, yb, zn);
                xa = xb;
                ya = yb;
                zc = zn;
            }
        }
    }

    pv.x = x;
    pv.y = y;
}

// Collects characters into upper case lines without comments and blanks.
static void pv_char (char c)
{
    if(c == '\n' || c == '\r') {
        bool second = est.prev && c != est.prev;    // LF of CR LF (or CR of LF CR)
        est.prev = second ? 0 : c;
        pv.line[pv.len] = '\0';
        if(pv.len)
            pv_execute();
        pv.len = 0;
        if(!second && pv.phase == Pv_Bounds)
            est_line_end();
#if DISPLAY_PREVIEW_3D
        if(pv.comment)
            pv_comment();
#endif
        pv.comment = false;
    } else if((est.prev = 0), c == ';' || c == '(') {
        pv.comment = true;              // ';': rest of the line
#if DISPLAY_PREVIEW_3D
        pv.cmt_len = 0;
#endif
    } else if(c == ')') {
        pv.comment = false;
#if DISPLAY_PREVIEW_3D
        pv_comment();
#endif
    }
#if DISPLAY_PREVIEW_3D
    else if(pv.comment) {
        if(pv.cmt_len < sizeof(pv.cmt) - 1)
            pv.cmt[pv.cmt_len++] = c >= 'a' && c <= 'z' ? c - 32 : c;
    }
#endif
    else if(!pv.comment && c > ' ' && pv.len < sizeof(pv.line) - 1)
        pv.line[pv.len++] = (c >= 'a' && c <= 'z') ? c - 32 : c;
}

static void pv_start (const char *name)
{
    char path[72];

    if(pv.file)
        vfs_close(pv.file);
    pv.file = NULL;
    pv.phase = Pv_Off;

    snprintf(path, sizeof(path), "/%s", name);
    if(state_get() != STATE_IDLE || !sdcard_getfs() || (pv.file = vfs_open(path, "r")) == NULL) {
        pv_stop(-1);
        return;
    }

    pv.any = pv.any_z = false;
    est.valid = est.bad = false;
    strlcpy(est.name, name, sizeof(est.name));
    est.bytes = 0;
    est.line = 1;
    est.step = 1;
    est.n = 1;
    est.tbl[0] = 0.0f;
    est.t = 0.0f;
    est.prev = 0;
#if DISPLAY_PREVIEW_3D
    memset(pv.tool_d, 0, sizeof(pv.tool_d));
    pv.tools = 0;
    pv.hw = pv.hh = 0;
    pv.hscale = 0.0f;
#endif
    pv_reset_parser();
    pv.phase = Pv_Bounds;
}

static void pv_poll (sys_state_t state)
{
    if(pv.phase == Pv_Off)
        return;

    if(state != STATE_IDLE) {           // a job or jog has started: give up, the display asks again
        pv_stop(-1);
        return;
    }

    if(pv.phase == Pv_Send) {
        char body[16 + PV_W_MAX / 4];
        for(uint_fast8_t n = 0; n < PV_ROWS_CALL && pv.row < pv.h; n++, pv.row++) {
            char *p = body + sprintf(body, "PR,%u,", pv.row);
            const uint8_t *bits = &pv.bits[pv.row * (pv.w / 8)];
            for(uint_fast16_t k = 0; k < pv.w / 8; k++)
                p += sprintf(p, "%02X", bits[k]);
            send_line(body);
        }
        if(pv.row == pv.h) {
#if DISPLAY_PREVIEW_3D
            if(pv.any_z && pv.hw) {
                snprintf(body, sizeof(body), "PH,%.3f,%.3f,%.3f,%.3f,%u,%u,%.3f", pv.hx0, pv.hy0, pv.hx1, pv.hy1, pv.hw, pv.hh,
                          pv.dmax);
                send_line(body);
                pv.row = 0;
                pv.phase = Pv_SendDepth;
                return;
            }
#endif
            pv_stop(pv.h);
        }
        return;
    }

#if DISPLAY_PREVIEW_3D
    // depth rows in halves: PZ,<row>,<first pixel>,<one hex digit per pixel>
    if(pv.phase == Pv_SendDepth) {
        char body[24 + PV_W_MAX / 2];
        uint16_t half = pv.hw / 2;
        for(uint_fast8_t n = 0; n < PV_ROWS_CALL * 2 && pv.row < pv.hh * 2; n++, pv.row++) {
            uint16_t y = pv.row / 2, x0 = (pv.row & 1) ? half : 0, x1 = (pv.row & 1) ? pv.hw : half;
            char *p = body + sprintf(body, "PZ,%u,%u,", y, x0);
            for(uint_fast16_t x = x0; x < x1; x++) {
                uint8_t b = pv.depth[(y * pv.hw + x) >> 1];
                *p++ = "0123456789ABCDEF"[x & 1 ? b & 0x0F : b >> 4];
            }
            *p = '\0';
            send_line(body);
        }
        if(pv.row == pv.hh * 2)
            pv_stop(pv.h);
        return;
    }
#endif

    char buf[64];
    size_t total = 0, n = 0;

    while(total < PV_BYTES_CALL && (n = vfs_read(buf, 1, sizeof(buf), pv.file)) > 0) {
        for(size_t k = 0; k < n; k++)
            pv_char(buf[k]);
        total += n;
        if(pv.phase == Pv_Bounds)
            est.bytes += n;
    }

    if(n > 0)
        return;     // more to read in the next call

    pv_char('\n');

    if(pv.phase == Pv_Bounds) {
        est.total = est.t;
        est.valid = !est.bad && est.total > 0.0f;
        est.cur = 0;
        if(!pv.any) {
            pv_stop(0);     // nothing is burned/cut
            return;
        }
        float dx = fmaxf(pv.x1 - pv.x0, 0.1f), dy = fmaxf(pv.y1 - pv.y0, 0.1f);
        pv.scale = fminf((PV_W_MAX - 1) / dx, (PV_H_MAX - 1) / dy);
        pv.w = ((uint16_t)(dx * pv.scale) + 8) & ~7;
        pv.h = (uint16_t)(dy * pv.scale) + 1;
        if(pv.w > PV_W_MAX) pv.w = PV_W_MAX;
        if(pv.h > PV_H_MAX) pv.h = PV_H_MAX;
        memset(pv.bits, 0, sizeof(pv.bits));
#if DISPLAY_PREVIEW_3D
        // depth map: the bounds widened by the largest tool radius, with its own scale
        if(pv.any_z) {
            float rm = 0.0f;
            for(int t = 0; t < PV_TOOLS; t++)
                rm = fmaxf(rm, pv.tool_d[t] * 0.5f);
            pv.dmax = rm * 2.0f;
            pv.hx0 = pv.x0 - rm - 1.0f; pv.hx1 = pv.x1 + rm + 1.0f;
            pv.hy0 = pv.y0 - rm - 1.0f; pv.hy1 = pv.y1 + rm + 1.0f;
            float hdx = pv.hx1 - pv.hx0, hdy = pv.hy1 - pv.hy0;
            pv.hscale = fminf((PV_W_MAX - 1) / hdx, (PV_H_MAX - 1) / hdy);
            pv.hw = ((uint16_t)(hdx * pv.hscale) + 2) & ~1;
            pv.hh = (uint16_t)(hdy * pv.hscale) + 1;
            if(pv.hw > PV_W_MAX) pv.hw = PV_W_MAX;
            if(pv.hh > PV_H_MAX) pv.hh = PV_H_MAX;
            memset(pv.depth, 0, sizeof(pv.depth));
        }
#endif
        vfs_seek(pv.file, 0);
        pv_reset_parser();
        pv.phase = Pv_Draw;
    } else {
        char body[112];
        vfs_close(pv.file);
        pv.file = NULL;
        int n = snprintf(body, sizeof(body), "PB,%.3f,%.3f,%.3f,%.3f,%u,%u", pv.x0, pv.y0, pv.x1, pv.y1, pv.w, pv.h);
        if(pv.any_z)
            snprintf(body + n, sizeof(body) - n, ",%.3f,%.3f", pv.z0, pv.z1);
        send_line(body);
        pv.row = 0;
        pv.phase = Pv_Send;
    }
}

#else

static void pv_start (const char *name)
{
    send_line("PE,-1");
}

static void pv_poll (sys_state_t state)
{
}

#endif // SDCARD_ENABLE

// ------------------------------------------------------------------------
// Firmware update of the Octopus-Bridge from the SD card ($BRIDGE)
// ------------------------------------------------------------------------

#define DL_FW_FILE      "/bridge.bin"
#define DL_FW_BLOCK     1024        // as FW_BLOCK in the bridge
#define DL_FW_HELLO_MS  1000        // >FA expected within this time, asked again up to DL_FW_TRIES times
#define DL_FW_TRIES        5
#define DL_FW_ACK_MS    3000        // per block (the bridge erases flash meanwhile)
#define DL_FW_END_MS   10000        // image check at the end

typedef enum { Fw_Off, Fw_Hello, Fw_Send, Fw_Wait, Fw_End } fw_phase_t;

static struct {
    fw_phase_t phase;
    uint32_t size, sent, crc, t0;
    uint8_t tries, pct;
#if SDCARD_ENABLE
    vfs_file_t *file;
#endif
} fw = {0};

static bool fw_busy (void)
{
    return fw.phase != Fw_Off;
}

static void fw_stop (const char *text)
{
#if SDCARD_ENABLE
    if(fw.file)
        vfs_close(fw.file);
    fw.file = NULL;
#endif
    fw.phase = Fw_Off;
    report_message(text, Message_Info);
}

#if SDCARD_ENABLE

// CRC-32 as zlib / esp_rom_crc32_le(0, ...)
static uint32_t crc32_add (uint32_t crc, const uint8_t *p, size_t n)
{
    crc = ~crc;
    while(n--) {
        crc ^= *p++;
        for(uint_fast8_t k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320 & -(crc & 1));
    }
    return ~crc;
}

static void fw_hello (void)
{
    char body[40];

    snprintf(body, sizeof(body), "FW,%lu,%08lx", (unsigned long)fw.size, (unsigned long)fw.crc);
    send_line(body);
    fw.t0 = hal.get_elapsed_ticks();
}

static status_code_t fw_command (sys_state_t state, char *args)
{
    vfs_stat_t st;
    uint8_t buf[256];
    size_t n;

    if(dl_stream == NULL)
        return Status_InvalidStatement;
    if(fw_busy())
        return Status_IdleError;
    if(!(state == STATE_IDLE || (state & STATE_ALARM)))
        return Status_IdleError;
    if(!sdcard_getfs())
        return Status_SDNotMounted;
    if(vfs_stat(DL_FW_FILE, &st) != 0 || st.st_size == 0 || (fw.file = vfs_open(DL_FW_FILE, "r")) == NULL)
        return Status_FileOpenFailed;

    // CRC over the whole file first (about a second for 1 MB), then from the start again
    fw.crc = 0;
    while((n = vfs_read(buf, 1, sizeof(buf), fw.file)) > 0)
        fw.crc = crc32_add(fw.crc, buf, n);
    vfs_seek(fw.file, 0);

    fw.size = st.st_size;
    fw.sent = 0;
    fw.tries = 1;
    fw.pct = 0;
    fw.phase = Fw_Hello;
    fw_hello();
    report_message("Bridge update: started, the display link pauses", Message_Info);

    return Status_OK;
}

// called from the realtime handler while an update runs
static void fw_poll (void)
{
    uint32_t now = hal.get_elapsed_ticks();

    switch(fw.phase) {

        case Fw_Hello:
            if(now - fw.t0 >= DL_FW_HELLO_MS) {
                if(++fw.tries > DL_FW_TRIES)
                    fw_stop("Bridge update: no answer (bridge firmware before 0.4? flash it once over USB)");
                else
                    fw_hello();
            }
            break;

        case Fw_Send: {
            // The driver waits for room in its small TX buffer and runs the realtime handlers meanwhile, so
            // this function is entered again while the block is being written: the phase is Fw_Wait before
            // the first byte goes out, and a guard keeps a second block from starting in between.
            static uint8_t block[DL_FW_BLOCK];
            static bool writing = false;
            if(writing)
                break;
            size_t want = fw.size - fw.sent < DL_FW_BLOCK ? fw.size - fw.sent : DL_FW_BLOCK;
            if(vfs_read(block, 1, want, fw.file) != want) {
                fw_stop("Bridge update: read error");
                break;
            }
            fw.phase = Fw_Wait;
            fw.t0 = now;
            writing = true;
            if(dl_stream->write_n)
                dl_stream->write_n(block, (uint16_t)want);
            else for(size_t i = 0; i < want; i++)
                dl_stream->write_char(block[i]);
            writing = false;
            fw.t0 = hal.get_elapsed_ticks();    // the answer is timed from the end of the block
            break;
        }

        case Fw_Wait:
            if(now - fw.t0 >= DL_FW_ACK_MS)
                fw_stop("Bridge update: no answer to a block");
            break;

        case Fw_End:
            if(now - fw.t0 >= DL_FW_END_MS)
                fw_stop("Bridge update: no answer at the end");
            break;

        default:
            break;
    }
}

// >FA, >FK, >FD from the bridge
static void fw_answer (const char *line)
{
    char text[48];

    if(!fw_busy())
        return;

    if(!strncmp(line, "FA,", 3) && fw.phase == Fw_Hello) {
        if(line[3] == '1')
            fw.phase = Fw_Send;
        else
            fw_stop("Bridge update: refused by the bridge");
    } else if(!strncmp(line, "FK,", 3) && fw.phase == Fw_Wait) {
        uint32_t got = strtoul(line + 3, NULL, 10);
        size_t want = fw.size - fw.sent < DL_FW_BLOCK ? fw.size - fw.sent : DL_FW_BLOCK;
        if(got != fw.sent + want) {
            fw_stop("Bridge update: out of step");
            return;
        }
        fw.sent = got;
        uint8_t pct = (uint8_t)((uint64_t)fw.sent * 100 / fw.size);
        if(pct / 10 != fw.pct / 10) {
            snprintf(text, sizeof(text), "Bridge update: %u %%", pct);
            report_message(text, Message_Info);
        }
        fw.pct = pct;
        fw.phase = fw.sent == fw.size ? Fw_End : Fw_Send;
        fw.t0 = hal.get_elapsed_ticks();
    } else if(!strncmp(line, "FD,", 3)) {
        fw_stop(line[3] == '1' ? "Bridge update: done, the bridge restarts" : "Bridge update: failed (image check)");
    }
}

#else

static void fw_poll (void)
{
}

static void fw_answer (const char *line)
{
}

#endif // SDCARD_ENABLE

// ------------------------------------------------------------------------
// Errors and settings
// ------------------------------------------------------------------------

static status_message_ptr prev_status_message;
static uint32_t sd_job_seen = 0;    // ms, last time an SD job was running

// Errors go to the display too, also those of SD jobs (the file stream reports them after it has
// ended the job, a job that ran until shortly before counts).
static status_code_t dl_status_message (status_code_t status)
{
    if(status != Status_OK && status != Status_Handled && dl_stream) {
        char body[24];
        snprintf(body, sizeof(body), "ER,%u,%d", (unsigned)status, hal.get_elapsed_ticks() - sd_job_seen < 500 ? 1 : 0);
        send_line(body);
    }

    return prev_status_message ? prev_status_message(status) : status;
}

#define SET_MAX 220

typedef struct {
    const setting_detail_t *setting;
    uint8_t offset;
} set_entry_t;

static set_entry_t set_all[SET_MAX];
static uint16_t set_n = 0, set_sent = 0;
static bool set_sending = false;

static bool set_collect (const setting_detail_t *setting, uint_fast16_t offset, void *data)
{
    if(set_n < SET_MAX) {
        set_all[set_n].setting = setting;
        set_all[set_n].offset = (uint8_t)offset;
        set_n++;
    }

    return true;
}

static int set_cmp (const void *a, const void *b)
{
    const set_entry_t *ea = (const set_entry_t *)a, *eb = (const set_entry_t *)b;

    return (int)(ea->setting->id + ea->offset) - (int)(eb->setting->id + eb->offset);
}

// Same selection as $$, sorted by number.
static void settings_collect (void)
{
    setting_details_t *details = settings_get_details();

    set_n = 0;

    do {
        for(uint_fast16_t i = 0; i < details->n_settings; i++) {
            const setting_detail_t *s = &details->settings[i];
            bool hidden = (s->id == Setting_HomingFeedRate || s->id == Setting_HomingSeekRate)
                           ? settings.homing.flags.per_axis_feedrates
                           : s->flags.hidden;

            if(hidden || s->value == NULL || s->flags.increment)
                continue;

            if(s->group == Group_Axis0)
                settings_iterator(s, set_collect, NULL);    // one entry per axis
            else if(s->is_available == NULL || s->is_available(s, 0))
                set_collect(s, 0, NULL);
        }
    } while((details = details->next));

    qsort(set_all, set_n, sizeof(set_entry_t), set_cmp);
}

// $SV|<id>|<group>|<editable>|<datatype>|<value>|<unit>|<min>|<max>|<name>|<format>
static void send_setting (const set_entry_t *e)
{
    const setting_detail_t *s = e->setting;
    char body[200], group[24], name[48];
    const char *value = setting_get_value(s, e->offset);
    bool editable = s->datatype != Format_String && s->datatype != Format_Password && s->datatype != Format_IPv4;
    bool list = s->datatype == Format_Bitfield || s->datatype == Format_XBitfield || s->datatype == Format_RadioButtons;

    if(s->group == Group_Axis0) {
        snprintf(group, sizeof(group), "%s-axis", axis_letter[e->offset]);
        snprintf(name, sizeof(name), "%s%s", axis_letter[e->offset], s->name);
    } else {
        const setting_group_detail_t *d = setting_get_group_details(settings_normalize_group(s->group));
        snprintf(group, sizeof(group), "%s", d && d->name ? d->name : "Other");
        snprintf(name, sizeof(name), "%s", s->name);
    }

    snprintf(body, sizeof(body), "SV|%u|%s|%d|%u|%.24s|%.10s|%.10s|%.10s|%.40s|%.50s", (unsigned)(s->id + e->offset), group,
              editable ? 1 : 0, (unsigned)s->datatype, value ? value : "", s->unit ? s->unit : "",
              s->min_value ? s->min_value : "", s->max_value ? s->max_value : "", name,
              list && s->format ? s->format : "");

    // the checksum separator and line ends may not appear in the text
    for(char *p = body; *p; p++) {
        if(*p == '*' || *p == '\n' || *p == '\r')
            *p = ' ';
    }

    send_line(body);
}

static void settings_start (void)
{
    settings_collect();
    set_sent = 0;
    set_sending = true;
}

// One setting again after a change (>SR,<id>)
static void setting_resend (unsigned id)
{
    for(uint_fast16_t i = 0; i < set_n; i++) {
        if((unsigned)(set_all[i].setting->id + set_all[i].offset) == id) {
            send_setting(&set_all[i]);
            return;
        }
    }
}

static void settings_poll (void)
{
    if(!set_sending)
        return;

    for(uint_fast8_t n = 0; n < 2 && set_sent < set_n; n++)
        send_setting(&set_all[set_sent++]);

    if(set_sent == set_n) {
        char body[16];
        snprintf(body, sizeof(body), "SE,%u", set_n);
        send_line(body);
        set_sending = false;
    }
}

// ------------------------------------------------------------------------
// Sender over WiFi: the display passes a TCP connection (port 23) through to a second UART.
// While a sender is connected that UART is the active grblHAL stream, like telnet.
// ------------------------------------------------------------------------

static const io_stream_t *sender = NULL;
static bool sender_active = false, sender_stop = false;

// While the UART is not the active stream its input is dropped, realtime commands included.
static bool sender_drop (uint8_t c)
{
    return true;
}

static void sender_connect (bool on)
{
    if(sender == NULL || on == sender_active)
        return;

    if(on) {
        sender->reset_read_buffer();
        sender_active = stream_connect(sender);
    } else {
        // the connection is gone while a job runs: hold, the laser/spindle is switched off once the
        // machine stands (see sender_poll), the job can be resumed or aborted on the display
        if(state_get() & (STATE_CYCLE | STATE_JOG)) {
            grbl.enqueue_realtime_command(CMD_FEED_HOLD);
            sender_stop = true;
        }
        stream_disconnect(sender);
        sender->set_enqueue_rt_handler(sender_drop);
        sender_active = false;
    }
}

static void sender_poll (sys_state_t state)
{
    // no line from the display for too long: the WiFi connection cannot be up any more
    if(sender_active && hal.get_elapsed_ticks() - last_rx > DL_TIMEOUT_MS)
        sender_connect(false);

    if(sender_stop && (state & STATE_HOLD) && sys.holding_state == Hold_Complete) {
        if(spindle_is_on())
            grbl.enqueue_realtime_command(CMD_OVERRIDE_SPINDLE_STOP);
        sender_stop = false;
    }
    if(sender_stop && !(state & (STATE_CYCLE | STATE_HOLD | STATE_JOG)))
        sender_stop = false;
}

// ------------------------------------------------------------------------
// Receiving
// ------------------------------------------------------------------------

static void handle_line (char *line)
{
    char *star = strrchr(line, '*');    // a command line may contain '*' itself
    uint8_t sum = 0;

    if(star == NULL)
        return;

    *star = '\0';
    for(char *p = line; *p; p++)
        sum ^= (uint8_t)*p;

    if(strtoul(star + 1, NULL, 16) != sum)
        return;

    // The display sends a command line again when the answer does not arrive in time (slow WiFi). A line
    // that has been accepted is only acknowledged again, never run twice: a relative move (jog step) would
    // go double. The id is forgotten after DL_REPEAT_MS and when the display was away (it starts at a
    // random id after a restart).
    static char done_id[9] = "";
    static uint32_t done_at = 0;
    uint32_t now = hal.get_elapsed_ticks();

    if(now - last_rx > DL_TIMEOUT_MS || now - done_at > DL_REPEAT_MS)
        *done_id = '\0';
    last_rx = now;

    if(!strncmp(line, "RT,", 3))
        grbl.enqueue_realtime_command((char)strtoul(line + 3, NULL, 16));

    else if(!strncmp(line, "GC,", 3)) {
        char *id = line + 3, *cmd = strchr(id, ','), ack[24];
        if(cmd) {
            *cmd++ = '\0';
            bool ok = *id && *done_id && !strncmp(id, done_id, sizeof(done_id) - 1);    // repeated: done already
            if(!ok && (ok = *cmd && grbl.enqueue_gcode(cmd))) {
                strncpy(done_id, id, sizeof(done_id) - 1);
                done_id[sizeof(done_id) - 1] = '\0';
                done_at = now;
            }
            snprintf(ack, sizeof(ack), "AK,%.8s,%d", id, ok ? 1 : 0);
            send_line(ack);
        }
    }

    else if(!strcmp(line, "FL"))
        send_file_list();

    else if(!strncmp(line, "LF,", 3))
        pulse_start_cmd(line + 3);

    else if(!strncmp(line, "PV,", 3))
        pv_start(line + 3);

    else if(!strcmp(line, "SL"))
        settings_start();

    else if(!strncmp(line, "SR,", 3))
        setting_resend(strtoul(line + 3, NULL, 10));

    else if(!strncmp(line, "TC,", 3))
        sender_connect(line[3] == '1');

    else if(!strncmp(line, "GL,", 3)) {
        if(!gamepad_learn(line[3] == '1'))
            send_line("GK,-1");
    }

    else if(!strncmp(line, "GP,", 3)) {
        gamepad_pair((uint8_t)(line[3] - '0'));
        gamepad_report(true);
    }

    else if(!strncmp(line, "JS,", 3)) {
        if(line[3] >= '0' && line[3] < '0' + (char)(sizeof(jog_step_val) / sizeof(jog_step_val[0])))
            jog_step = (uint8_t)(line[3] - '0');
        gamepad_report(true);
    }

    else if(!strncmp(line, "FA,", 3) || !strncmp(line, "FK,", 3) || !strncmp(line, "FD,", 3))
        fw_answer(line);    // answers of the Octopus-Bridge during $BRIDGE
}

static void receive (void)
{
    // GC,<id>,<command line of up to 95 characters (queue of the display)>*hh fits
    static char line[128];
    static uint8_t len = 0;
    int32_t c;

    while((c = dl_stream->read()) != SERIAL_NO_DATA) {
        if(c == '>')
            len = 0;
        else if(c == '\n' || c == '\r') {
            line[len] = '\0';
            if(len > 4)
                handle_line(line);
            len = 0;
        } else if(len < sizeof(line) - 1)
            line[len++] = (char)c;
        else
            len = 0;    // too long: discard
    }
}

// ------------------------------------------------------------------------
// Sending
// ------------------------------------------------------------------------

static uint16_t status_flags (sys_state_t state)
{
    uint16_t flags = 0;

    if(sys.blocking_event)
        flags |= DL_FLAG_BLOCKING;
    if((state & STATE_HOLD) && sys.holding_state == Hold_Complete)
        flags |= DL_FLAG_HOLD_DONE;
    if(spindle_is_on())
        flags |= DL_FLAG_SPINDLE_ON;
    if(!sys.blocking_event && settings.limits.flags.hard_enabled && settings.limits.flags.check_at_init &&
        (limit_signals_merge(hal.limits.get_state()).value & sys.hard_limits.mask))
        flags |= DL_FLAG_LIMIT_ON;
    if(!sys.blocking_event && (state & STATE_ALARM) && sys.alarm == Alarm_HomingRequired)
        flags |= DL_FLAG_HOMING_LOCK;
    if(settings.homing.flags.override_locks)
        flags |= DL_FLAG_FORCE_UNLOCK;
    if(hal.probe.get_state && hal.probe.get_state().triggered)
        flags |= DL_FLAG_PROBE_ON;
    if(sys.flags.probe_succeeded)
        flags |= DL_FLAG_PROBE_OK;
    if(pulse_on)
        flags |= DL_FLAG_LASER_TEST;

    return flags;
}

static void send_status (sys_state_t state)
{
    char body[200];
    float mpos[N_AXIS], wpos[3];
    int pct = -1;
    uint16_t flags = status_flags(state);
    spindle_ptrs_t *spindle = spindle_get(0);

    system_convert_array_steps_to_mpos(mpos, sys.position);
    for(uint_fast8_t i = 0; i < 3; i++)
        wpos[i] = mpos[i] - gc_get_offset(i, true);

#if SDCARD_ENABLE
    stream_job_t *job;
    if((job = stream_get_job_info()) && job->size) {
        pct = (int)((uint64_t)job->pos * 1000 / job->size);
        // file of the last preview: progress from the line being executed, weighted by the estimated times
        const char *jn = *job->name == '/' ? job->name + 1 : job->name, *pn = *est.name == '/' ? est.name + 1 : est.name;
        if(est.valid && est.bytes == job->size && !strcmp(jn, pn)) {
            plan_block_t *block = plan_get_current_block();
            uint32_t now = hal.get_elapsed_ticks();
            if(block && block->line_number > 0 && (uint32_t)block->line_number != est.cur) {
                est.cur = (uint32_t)block->line_number;
                est.cur_t0 = now;
            }
            if(est.cur) {
                // within the line: its share by the time it runs already (at most 95 %, a slow line waits)
                float done = est_done(est.cur), dur = est_done(est.cur + 1) - done;
                if(dur > 0.0f && state == STATE_CYCLE)
                    done += dur * fminf(0.95f, (now - est.cur_t0) / 1000.0f / dur);
                pct = (int)(done * 1000.0f / est.total);
                pct = pct < 0 ? 0 : (pct > 999 ? 999 : pct);
            } else
                pct = 0;
        }
        flags |= DL_FLAG_SD_JOB;
        sd_job_seen = hal.get_elapsed_ticks();
    } else
        est.cur = 0;
#endif

    snprintf(body, sizeof(body), "DS,%u,%X,%u,%X,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.0f,%.0f,%u,%u,%u,%d,%u,%u",
              seq++, (unsigned)state, (unsigned)sys.alarm, (unsigned)flags,
              wpos[0], wpos[1], wpos[2], mpos[0], mpos[1], mpos[2],
              st_get_realtime_rate(), gc_state.modal.spindle[0].rpm,
              (unsigned)sys.override.feed_rate, (unsigned)sys.override.rapid_rate,
              (unsigned)(spindle && spindle->param ? spindle->param->override_pct : 100),
              pct, (unsigned)settings.mode, (unsigned)gc_state.modal.g5x_offset.id);
    send_line(body);
}

static void send_info (void)
{
    char body[120];
    spindle_ptrs_t *spindle = spindle_get(0);

    snprintf(body, sizeof(body), "DI,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.0f", -settings.axis[X_AXIS].max_travel,
              -settings.axis[Y_AXIS].max_travel, -settings.axis[Z_AXIS].max_travel,
              sys.work_envelope.min.values[X_AXIS], sys.work_envelope.min.values[Y_AXIS],
              sys.work_envelope.max.values[X_AXIS], sys.work_envelope.max.values[Y_AXIS],
              sys.work_envelope.min.values[Z_AXIS], spindle ? spindle->rpm_max : 0.0f);
    send_line(body);

    strcpy(body, "DN,");
#if SDCARD_ENABLE
    stream_job_t *job;
    if((job = stream_get_job_info()) && job->size)
        snprintf(body + 3, sizeof(body) - 3, "%s", job->name);
#endif
    send_line(body);
}

// The homing cycle runs no realtime handlers, the display would only see the silence: tell it at once.
static void dl_state_change (sys_state_t state)
{
    if(on_state_change)
        on_state_change(state);

    if(state == STATE_HOMING)
        send_status(state);
}

static void dl_realtime (sys_state_t state)
{
    uint32_t now = hal.get_elapsed_ticks();

    on_execute_realtime(state);

    receive();

    // bridge update: the UART carries only the image, no status lines meanwhile
    if(fw_busy()) {
        fw_poll();
        return;
    }

    pulse_poll(state);
    pv_poll(state);
    settings_poll();
    sender_poll(state);

    int8_t key;
    if((key = gamepad_learned()) >= 0) {
        char body[12];
        snprintf(body, sizeof(body), "GK,%d", key);
        send_line(body);
    }

    if(now - last_status >= DL_PERIOD_MS) {
        last_status = now;
        send_status(state);
    }

    if(now - last_info >= DL_INFO_MS) {
        last_info = now;
        send_info();
        gamepad_report(true);
    } else
        gamepad_report(false);
}

static void dl_report_options (bool newopt)
{
    on_report_options(newopt);

    if(!newopt)
        report_plugin("Display link", dl_stream == NULL ? DL_VERSION " (no serial port)" :
                       (hal.get_elapsed_ticks() - last_rx < DL_TIMEOUT_MS ?
                        (sender_active ? DL_VERSION " (connected, WiFi sender active)" : DL_VERSION " (connected)") :
                        DL_VERSION " (no display)"));
}

// ------------------------------------------------------------------------

void display_link_init (void)
{
    on_report_options = grbl.on_report_options;
    grbl.on_report_options = dl_report_options;

    if((dl_stream = stream_open_instance(DISPLAY_LINK_STREAM, DISPLAY_LINK_BAUD, dl_rx_char, "Display")) == NULL)
        return;

    on_execute_realtime = grbl.on_execute_realtime;
    grbl.on_execute_realtime = dl_realtime;

    on_state_change = grbl.on_state_change;
    grbl.on_state_change = dl_state_change;

#if DISPLAY_LINK_SENDER_STREAM != 255
    sender = stream_open_instance(DISPLAY_LINK_SENDER_STREAM, DISPLAY_LINK_SENDER_BAUD, sender_drop, "WiFi sender");
#endif

    prev_status_message = grbl.report.status_message;
    grbl.report.status_message = dl_status_message;

#if SDCARD_ENABLE
    static const sys_command_t dl_command_list[] = {
        { "BRIDGE", fw_command, { .noargs = 1 }, { .str = "update the Octopus-Bridge with bridge.bin from the SD card" } },
    };
    static sys_commands_t dl_commands = {
        .n_commands = sizeof(dl_command_list) / sizeof(sys_command_t),
        .commands = dl_command_list
    };
    system_register_commands(&dl_commands);
#endif
}

#endif // DISPLAY_LINK_ENABLE
