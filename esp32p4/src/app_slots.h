#pragma once

#include <stddef.h>
#include <stdint.h>

// Two firmwares on the display, each in its own app slot of default_16MB.csv:
//   app0 (0x010000) this CNC firmware, project name "grblhal-display-cnc"
//   app1 (0x650000) the Big-Deck firmware (F:\VisualCode\PC-Deck\bigdeck-p4), project name "bigdeck-p4"
// The project name is in the image header (esp_app_desc_t). Switching writes otadata
// (esp_ota_set_boot_partition) and restarts; NVS and the file system are not touched.
//
// Updates over the SD card or WiFi always go to the other slot. While that slot holds the Big-Deck, only a
// Big-Deck image may go there; the CNC firmware itself is then updated over USB (esptool at 0x10000).

#define APP_NAME        "grblhal-display-cnc"
#define APP_OTHER_NAME  "bigdeck-p4"

void app_slots_begin (void);            // reads the header of the other slot once (cheap, no checksum)
bool app_other_deck (void);             // the other slot holds the Big-Deck (header only)
bool app_switch (bool force);           // to the other slot and restart; false (with a message) when not possible
void app_console (const char *arg);     // console "app", "app switch", "app switch force"

// May an image starting with these bytes (at least 0x70) be written to the other slot? why: the reason if not
bool app_image_ok (const uint8_t *head, size_t n, const char **why);
