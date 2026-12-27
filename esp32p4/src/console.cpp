// Serial console on the USB-C "UART" (CH340): settings and diagnosis, see command() below.
// Upper case lines (the PC-Deck app of the Big-Deck firmware, if it still talks to this port) are ignored.

#include <Arduino.h>
#include <lvgl.h>
#include <WiFi.h>
#include "display.h"
#include "link.h"
#include "wlan.h"
#include "usb_link.h"
#include "sd_update.h"
#include "battery.h"
#include "map.h"
#include "app_slots.h"
#include "console.h"

// Console "shot": the screen as raw RGB565 (little endian) over the console, for tools/shot.py.
// "SHOT <w> <h> <bytes>\n", the pixel data, "\nSHOTEND\n". Blocks the main loop for about 14 s at 921600 baud.
static void shot (void)
{
    lv_obj_t *scr = lv_screen_active();
    int32_t w = lv_obj_get_width(scr), h = lv_obj_get_height(scr);
    uint32_t stride = lv_draw_buf_width_to_stride(w, LV_COLOR_FORMAT_RGB565);
    uint32_t size = stride * h;
    uint8_t *mem = (uint8_t *)heap_caps_aligned_alloc(64, size, MALLOC_CAP_SPIRAM);
    lv_draw_buf_t db;

    if(!mem) {
        Serial.println("shot: no memory");
        return;
    }
    lv_draw_buf_init(&db, w, h, LV_COLOR_FORMAT_RGB565, stride, mem, size);
    if(lv_snapshot_take_to_draw_buf(scr, LV_COLOR_FORMAT_RGB565, &db) != LV_RESULT_OK)
        Serial.println("shot: failed");
    else {
        Serial.printf("SHOT %ld %ld %lu\n", (long)w, (long)h, (unsigned long)size);
        for(uint32_t i = 0; i < size; i += 4096) {
            Serial.write(mem + i, min((uint32_t)4096, size - i));
            delay(1);
        }
        Serial.flush();
        Serial.print("\nSHOTEND\n");
    }
    heap_caps_free(mem);
}

// Settings over the serial console (lower case lines):
//   ssid <network>, pass <password>, ota <password>, name <name>, web 0|1|2, wifi on|off, batt [volts], status,
//   app [switch] (the two app slots, app_slots.h), shot (screen image, see tools/shot.py),
//   resync (restarts the video output when the picture is shifted sideways),
//   gpupdate <size> <crc32> (gamepad receiver firmware, see tools/gp_update.py)
static void command (char *line)
{
    {
        char *arg = strchr(line, ' ');
        if(arg)
            *arg++ = '\0';
        else
            arg = (char *)"";

        if(!strcmp(line, "ssid"))
            strlcpy(wifi_cfg.ssid, arg, sizeof(wifi_cfg.ssid));
        else if(!strcmp(line, "pass"))
            strlcpy(wifi_cfg.pass, arg, sizeof(wifi_cfg.pass));
        else if(!strcmp(line, "ota"))
            strlcpy(wifi_cfg.ota, arg, sizeof(wifi_cfg.ota));
        else if(!strcmp(line, "name"))
            wifi_set_host(arg);
        else if(!strcmp(line, "web"))
            wifi_set_web_mode((uint8_t)atoi(arg));
        else if(!strcmp(line, "wifi"))
            wifi_cfg.enabled = !strcmp(arg, "on");
        else if(!strcmp(line, "linklog")) {
            link_log = !strcmp(arg, "on");
            Serial.printf("link log %s\n",link_log ? "on" : "off");
            return;
        }
        else if(!strcmp(line, "scan")) {
            wifi_scan_console();
            return;
        }
        else if(!strcmp(line, "app")) {
            app_console(arg);
            return;
        }
        else if(!strcmp(line, "batt")) {
            battery_console(arg);
            return;
        }
        else if(!strcmp(line, "battlog")) {
            battlog_console(arg);
            return;
        }
        else if(!strcmp(line, "shot")) {
            disableLoopWDT();       // takes about 14 s
            shot();
            enableLoopWDT();
            return;
        }
        else if(!strcmp(line, "trace")) {
            trace_report();
            return;
        }
        else if(!strcmp(line, "gplog")) {
            gp_log = !strcmp(arg, "on");
            Serial.printf("gamepad log %s\n", gp_log ? "on" : "off");
            return;
        }
        else if(!strcmp(line, "gpupdate")) {
            disableLoopWDT();       // some minutes
            gp_update_console(arg);
            enableLoopWDT();
            return;
        }
        else if(!strcmp(line, "resync")) {
            uint32_t t = millis();
            bool ok = display_resync();
            Serial.printf("resync %s, %lu ms\n", ok ? "done" : "failed", (unsigned long)(millis() - t));
            return;
        }
        else if(strcmp(line, "status")) {
            Serial.println("commands: ssid <network>, pass <password>, ota <password>, name <name>, web 0|1|2, wifi on|off, batt [volts], battlog on|off|dump, app [switch], scan, shot, resync, trace, gplog on|off, gpupdate, status");
            return;
        }

        if(strcmp(line, "status") && strcmp(line, "web"))
            wifi_apply();       // stores the settings and (re)starts WiFi

        // passwords are not echoed
        Serial.printf("WiFi %s, network '%s', password %s, OTA password %s, name %s.local, web %u, state %d, IP %s\n",
                      wifi_cfg.enabled ? "on" : "off", wifi_cfg.ssid, *wifi_cfg.pass ? "set" : "empty",
                      *wifi_cfg.ota ? "set" : "empty", wifi_host(), wifi_web_mode(), (int)wifi_state(), wifi_ip());
        Serial.printf("CPU %u MHz\n", (unsigned)getCpuFrequencyMhz());
        // the least free stack and memory since the start
        Serial.printf("stack free at least: loop %u, usb_link %u, map %u bytes; memory free at least: internal %u (largest block %u), PSRAM %u bytes\n",
                      (unsigned)uxTaskGetStackHighWaterMark(NULL), (unsigned)usb_link_stack_free(), (unsigned)map_stack_free(),
                      (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                      (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
        Serial.printf("memory free now: internal %u, PSRAM %u bytes (largest block %u)\n",
                      (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
        if(WiFi.getMode() != WIFI_OFF)
            Serial.printf("WiFi transmit power %.2f dBm\n", WiFi.getTxPower() / 4.0f);
        usb_link_report();
        display_report();
    }
}

void console_poll (void)
{
    static char line[256];
    static size_t len = 0;

    while(Serial.available()) {
        char c = Serial.read();
        if(c == '\n' || c == '\r') {
            if(len) {
                line[len] = '\0';
                len = 0;
                if(*line < 'A' || *line > 'Z')
                    command(line);
            }
        } else if(len < sizeof(line) - 1)
            line[len++] = c;
    }
}
