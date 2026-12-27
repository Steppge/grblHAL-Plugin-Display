// grblHAL touch display: Elecrow CrowPanel Advanced 9" ESP32-P4 (1024x600, EK79007 + GT911).
// CNC firmware in app slot app0 (the Big-Deck firmware may be in app1, app_slots.h).
// Talks to the controller over USB to the Octopus-Bridge (usb_link.cpp, the gamepad receiver passed through)
// or its machine network; shared code in ../esp32common: link, WiFi with OTA and web interface.
// Firmware updates also from the microSD card at start (sd_update.cpp).

#include <Arduino.h>
#include <lvgl.h>
#include <WiFi.h>
#include <esp_task_wdt.h>
#include "display.h"
#include "touch.h"
#include "beep.h"
#include "link.h"
#include "wlan.h"
#include "ui.h"
#include "usb_link.h"
#include "sd_update.h"
#include "console.h"
#include "knob.h"
#include "idle.h"
#include "app_slots.h"
#include "battery.h"

#define UI_MS   100     // ui_update() interval
#define WDT_MS  20000   // loop() hangs this long: restart (longer than some calls to a WiFi chip that does not answer)

SET_LOOP_TASK_STACK_SIZE(16 * 1024);    // default 8 KB, the web status alone needs more than 2 KB

static uint32_t tick (void)
{
    return millis();
}

// Called by a firmware update, which blocks the main loop
static void ota_progress (unsigned pct)
{
    ui_ota_progress(pct);
    lv_refr_now(NULL);
}

void setup (void)
{
    Serial.setRxBufferSize(16384);  // gpupdate: blocks of the receiver firmware
    Serial.begin(CONSOLE_BAUD);     // display_config.h
    // the receive interrupt by default only comes at 120 of the 128 FIFO bytes: 8 bytes = 87 us at 921600 baud,
    // too little room against other interrupts. 32 leaves 1 ms.
    Serial.setRxFIFOFull(32);
    delay(200);
    Serial.printf("\ngrblHAL display P4 %s, built %s %s, chip rev %d, %u MHz, PSRAM %u bytes\n", DISPLAY_VERSION, __DATE__, __TIME__,
                  ESP.getChipRevision(), ESP.getCpuFreqMHz(), ESP.getPsramSize());
    display_boot_info();
    app_slots_begin();              // before the SD update: it may not overwrite the Big-Deck

    lv_init();
    lv_tick_set_cb(tick);

    lv_display_t *disp = display_begin();
    Serial.println(disp ? "display ok" : "display FAILED");
    if(disp) {
        if(touch_begin())
            Serial.println("touch ok");
        touch_indev(disp);          // also without an answer: it is reset and asked again (touch_read())
    }

    sd_update_check(disp != NULL);  // before WiFi: the card and the WiFi chip share the SDMMC host

    beep_begin();
    battery_begin();
    link_begin();
    usb_link_begin();
    wifi_begin(ota_progress);       // before the user interface: the WiFi chip link needs internal DMA memory
    knob_begin();
    idle_begin();
    if(disp) {
        ui_init();
        idle_ui();
    }
    Serial.printf("free internal RAM %u bytes, PSRAM %u bytes\n", heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    wifi_boot_done();               // WiFi connects last, some seconds after the rest is up

    // The framework only watches the idle task of core 0 (5 s): loop() too, else a hang leaves a dead screen
    // with a dead STOP button until the power is switched off. SD jobs run on in the controller.
    esp_task_wdt_config_t wdt = {};
    wdt.timeout_ms = WDT_MS;
    wdt.idle_core_mask = 1 << 0;
    wdt.trigger_panic = true;
    if(esp_task_wdt_reconfigure(&wdt) == ESP_OK)
        enableLoopWDT();
    else
        Serial.println("watchdog: not changed, loop() is not watched");
}

void loop (void)
{
    trace_beat(0);
    static uint32_t last_ui = 0;

    trace_step(0, 1);
    link_poll();
    trace_step(0, 2);
    console_poll();
    knob_poll();
    idle_poll();
    trace_step(0, 3);
    display_poll();                 // video output: resync after an underrun
    trace_step(0, 4);
    battery_poll();

    // firmware updates only while the machine is idle, in alarm or not connected
    trace_step(0, 5);
    wifi_poll(!mc.online || mc.state == STATE_IDLE || (mc.state & (STATE_ALARM | STATE_ESTOP)));
    trace_step(0, 6);
    wifi_time_poll();
    trace_step(0, 7);

    // the machine network only without the USB cable (the bridge has its access point off meanwhile);
    // at start the bridge gets 3 s to open the USB channel
    static uint32_t usb_seen = 3000;
    if(usb_link_mounted())
        usb_seen = millis();
    wifi_machine_allowed(millis() - usb_seen > 300);

    static int last_wifi = -1, traced_wifi = -1;    // for the link log: WiFi state changes
    if((int)wifi_state() != traced_wifi) {
        traced_wifi = (int)wifi_state();
        trace("wifi %d", traced_wifi);
    }
    if(link_log && (int)wifi_state() != last_wifi) {
        last_wifi = (int)wifi_state();
        Serial.printf("[%lu] wifi state %d, IP %s\n",(unsigned long)millis(), last_wifi, wifi_ip());
    }

    // redraw as soon as a status line came in, so the position follows the controller's timing;
    // without status lines every UI_MS
    static uint32_t last_count = 0;
    if(mc.status_count != last_count || millis() - last_ui >= UI_MS) {
        last_count = mc.status_count;
        last_ui = millis();
        trace_step(0, 8);
        ui_update();
    }

    trace_step(0, 9);
    lv_timer_handler();
    trace_step(0, 10);
    delay(2);
}
